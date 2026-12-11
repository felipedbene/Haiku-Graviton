// debeos-aws -- a minimal, native AWS client for DeBeOS on Haiku arm64.
//
// It exists to retire the ephemeral Linux publish peer (DeBeOS #120): the repo
// publish path needs bulk S3 (mirror ~1900 objects down, rebuild the index,
// mirror up with --delete) plus a CloudFront invalidation -- operations the
// single-file native S3 helper in debeos-ssm-agent cannot do. Full aws-cli is
// Python + C extensions; this covers the exact verbs the publish flow calls,
// in one CGO-free Go binary that cross-builds for GOOS=haiku GOARCH=arm64 with
// the korli-go toolchain and links pure-Go TLS (proven on Graviton, see
// graviton/docs/archive/go-arm64-bringup-scope.md M2).
//
// Verbs (a deliberate subset of `aws s3` / `aws cloudfront`):
//
//	debeos-aws s3 ls   [s3://bucket[/prefix]]
//	debeos-aws s3 cp   <src> <dst>           # local<->s3 or s3<->s3, one object;
//	                                         # "-" is stdin (src) or stdout (dst)
//	debeos-aws s3 sync <src> <dst> [--delete] [--exclude GLOB] [--include GLOB]
//	debeos-aws s3 rm   <s3://bucket/key>
//	debeos-aws cloudfront create-invalidation --distribution-id ID --paths /a /b
//
// Credentials come from the default AWS chain (env, shared config, and -- the
// point for a headless Graviton box -- the EC2 instance-role provider over
// IMDS). Region: --region, AWS_REGION/AWS_DEFAULT_REGION, or IMDS placement.
package main

import (
	"context"
	"crypto/md5"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"path"
	"path/filepath"
	"sort"
	"strings"
	"time"

	"github.com/aws/aws-sdk-go-v2/aws"
	"github.com/aws/aws-sdk-go-v2/config"
	"github.com/aws/aws-sdk-go-v2/feature/s3/manager"
	"github.com/aws/aws-sdk-go-v2/service/cloudfront"
	cftypes "github.com/aws/aws-sdk-go-v2/service/cloudfront/types"
	"github.com/aws/aws-sdk-go-v2/service/s3"
	"github.com/aws/aws-sdk-go-v2/service/s3/types"
)

func main() {
	if len(os.Args) < 2 {
		usage()
		os.Exit(2)
	}
	ctx := context.Background()
	var err error
	switch os.Args[1] {
	case "s3":
		err = runS3(ctx, os.Args[2:])
	case "cloudfront":
		err = runCloudFront(ctx, os.Args[2:])
	case "-h", "--help", "help":
		usage()
		return
	case "version":
		fmt.Println("debeos-aws " + version)
		return
	default:
		fmt.Fprintf(os.Stderr, "debeos-aws: unknown command %q\n", os.Args[1])
		usage()
		os.Exit(2)
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "debeos-aws: "+err.Error())
		os.Exit(1)
	}
}

const version = "0.2.0"

func usage() {
	fmt.Fprint(os.Stderr, `usage:
  debeos-aws s3 ls   [s3://bucket[/prefix]]
  debeos-aws s3 cp   <src> <dst>           (local<->s3 or s3<->s3; "-" = stdin/stdout)
  debeos-aws s3 sync <src> <dst> [--delete] [--exclude GLOB] [--include GLOB]
  debeos-aws s3 rm   <s3://bucket/key>
  debeos-aws cloudfront create-invalidation --distribution-id ID --paths /a /b ...
  debeos-aws version

Credentials: default AWS chain (env, shared config, EC2 instance role via IMDS).
Region: --region flag, AWS_REGION/AWS_DEFAULT_REGION, or IMDS.
Multipart: DEBEOS_AWS_PART_SIZE_MB (default 64, raised automatically so a file
never needs more than 10000 parts), DEBEOS_AWS_CONCURRENCY (default 8).
Verification: sizes always; downloads also recompute the ETag (MD5) from the
written file. DEBEOS_AWS_VERIFY=full adds that to uploads, =0 drops it.
`)
}

// ---- shared config / clients -------------------------------------------------

// region is an optional global override parsed off any subcommand's args.
func loadConfig(ctx context.Context, region string) (aws.Config, error) {
	var opts []func(*config.LoadOptions) error
	if region != "" {
		opts = append(opts, config.WithRegion(region))
	}
	cfg, err := config.LoadDefaultConfig(ctx, opts...)
	if err != nil {
		return cfg, fmt.Errorf("load AWS config: %w", err)
	}
	if cfg.Region == "" {
		// IMDS did not yield a region and none was configured; default to the
		// project's home region rather than failing with an opaque SDK error.
		cfg.Region = "us-east-2"
	}
	return cfg, nil
}

// popRegion strips a "--region R" (or "--region=R") pair from args, returning
// the value and the remaining args. Keeps every verb region-aware uniformly.
func popRegion(args []string) (string, []string) {
	region := os.Getenv("AWS_REGION")
	if region == "" {
		region = os.Getenv("AWS_DEFAULT_REGION")
	}
	out := args[:0:0]
	for i := 0; i < len(args); i++ {
		a := args[i]
		switch {
		case a == "--region" && i+1 < len(args):
			region = args[i+1]
			i++
		case strings.HasPrefix(a, "--region="):
			region = a[len("--region="):]
		default:
			out = append(out, a)
		}
	}
	return region, out
}

// ---- S3 URI parsing ----------------------------------------------------------

type s3ref struct {
	bucket string
	key    string // may be empty (bucket root) or end in "/" (prefix)
}

func isS3(s string) bool { return strings.HasPrefix(s, "s3://") }

func parseS3(s string) (s3ref, error) {
	if !isS3(s) {
		return s3ref{}, fmt.Errorf("not an s3 uri: %q", s)
	}
	rest := strings.TrimPrefix(s, "s3://")
	b, k, _ := strings.Cut(rest, "/")
	if b == "" {
		return s3ref{}, fmt.Errorf("empty bucket in %q", s)
	}
	return s3ref{bucket: b, key: k}, nil
}

// ---- s3 dispatch -------------------------------------------------------------

func runS3(ctx context.Context, args []string) error {
	if len(args) < 1 {
		return errors.New("s3: need a subcommand (ls|cp|sync|rm)")
	}
	sub := args[0]
	region, rest := popRegion(args[1:])
	cfg, err := loadConfig(ctx, region)
	if err != nil {
		return err
	}
	cl := newS3Client(cfg)
	switch sub {
	case "ls":
		return s3ls(ctx, cl, rest)
	case "cp":
		return s3cp(ctx, cfg, cl, rest)
	case "sync":
		return s3sync(ctx, cfg, cl, rest)
	case "rm":
		return s3rm(ctx, cl, rest)
	default:
		return fmt.Errorf("s3: unknown subcommand %q", sub)
	}
}

// s3 ls -----------------------------------------------------------------------

func s3ls(ctx context.Context, cl *s3.Client, args []string) error {
	if len(args) == 0 {
		// list buckets
		out, err := cl.ListBuckets(ctx, &s3.ListBucketsInput{})
		if err != nil {
			return err
		}
		for _, b := range out.Buckets {
			fmt.Printf("%s %s\n", b.CreationDate.Format("2006-01-02 15:04:05"), aws.ToString(b.Name))
		}
		return nil
	}
	ref, err := parseS3(args[0])
	if err != nil {
		return err
	}
	prefix := ref.key
	p := s3.NewListObjectsV2Paginator(cl, &s3.ListObjectsV2Input{
		Bucket:    &ref.bucket,
		Prefix:    &prefix,
		Delimiter: aws.String("/"),
	})
	for p.HasMorePages() {
		page, err := p.NextPage(ctx)
		if err != nil {
			return err
		}
		for _, cp := range page.CommonPrefixes {
			fmt.Printf("%28s %s\n", "PRE", aws.ToString(cp.Prefix))
		}
		for _, o := range page.Contents {
			fmt.Printf("%s %10d %s\n",
				aws.ToTime(o.LastModified).Format("2006-01-02 15:04:05"),
				aws.ToInt64(o.Size), aws.ToString(o.Key))
		}
	}
	return nil
}

// s3 cp -----------------------------------------------------------------------

func s3cp(ctx context.Context, cfg aws.Config, cl *s3.Client, args []string) error {
	if len(args) != 2 {
		return errors.New("s3 cp: need <src> <dst>")
	}
	src, dst := args[0], args[1]
	switch {
	case isS3(src) && isS3(dst):
		s, err := parseS3(src)
		if err != nil {
			return err
		}
		d, err := parseS3(dst)
		if err != nil {
			return err
		}
		_, err = cl.CopyObject(ctx, &s3.CopyObjectInput{
			Bucket:     &d.bucket,
			Key:        &d.key,
			CopySource: aws.String(s.bucket + "/" + s.key),
		})
		return err
	case isS3(src):
		s, err := parseS3(src)
		if err != nil {
			return err
		}
		if dst == "-" {
			return downloadStdout(ctx, cl, s, os.Stdout)
		}
		local := dst
		if strings.HasSuffix(dst, "/") || isDir(dst) {
			local = filepath.Join(dst, path.Base(s.key))
		}
		return downloadOne(ctx, cl, s, local)
	case isS3(dst):
		d, err := parseS3(dst)
		if err != nil {
			return err
		}
		if d.key == "" || strings.HasSuffix(d.key, "/") {
			if src == "-" {
				return errors.New("s3 cp: an upload from stdin needs a full destination key")
			}
			d.key = strings.TrimSuffix(d.key, "/") + "/" + filepath.Base(src)
			d.key = strings.TrimPrefix(d.key, "/")
		}
		if src == "-" {
			return uploadStream(ctx, cl, os.Stdin, d)
		}
		return uploadOne(ctx, cl, src, d)
	default:
		return errors.New("s3 cp: at least one of src/dst must be an s3:// uri")
	}
}

// ---- transfer primitives -------------------------------------------------------
//
// Every transfer here is checked end to end, because the failure these tools
// exist to prevent is a short file that looks complete (#1131: a binary cut short
// in transit was only caught by a sha256 several steps later). An upload is not
// reported until a HeadObject shows the object at exactly the local size, and a
// download is written to a sibling temp file and renamed into place only once its
// byte count matches the object's ContentLength -- an interrupted download never
// leaves a plausible-looking file at the destination.

const (
	mib = int64(1) << 20
	// S3 caps a multipart upload at 10000 parts and a part at 5 MiB minimum.
	maxUploadParts = 10000
	minPartSize    = 5 * mib
	// 64 MiB parts put a 20 GB raw image at ~300 parts: few enough requests that
	// per-request latency does not dominate, small enough that a retried part is
	// cheap. The SDK default (5 MiB) would need ~4000.
	defaultPartSizeMB  = 64
	defaultConcurrency = 8
)

// partSizeFor returns the part size to use for an object of size bytes: the
// configured size (DEBEOS_AWS_PART_SIZE_MB), clamped to S3's 5 MiB minimum and
// raised just enough that the upload fits in 10000 parts. size < 0 means unknown
// (a stream); the configured size is used as-is.
func partSizeFor(size int64) int64 {
	ps := envInt("DEBEOS_AWS_PART_SIZE_MB", defaultPartSizeMB) * mib
	if ps < minPartSize {
		ps = minPartSize
	}
	if size > 0 {
		if need := (size + maxUploadParts - 1) / maxUploadParts; need > ps {
			ps = need
		}
	}
	return ps
}

func envInt(name string, def int64) int64 {
	v := os.Getenv(name)
	if v == "" {
		return def
	}
	var n int64
	if _, err := fmt.Sscan(v, &n); err != nil || n <= 0 {
		return def
	}
	return n
}

func newUploader(cl *s3.Client, size int64) *manager.Uploader {
	return manager.NewUploader(cl, func(u *manager.Uploader) {
		u.PartSize = partSizeFor(size)
		u.Concurrency = int(envInt("DEBEOS_AWS_CONCURRENCY", defaultConcurrency))
		// A failed multipart upload is aborted, so it leaves no billed parts.
		u.LeavePartsOnError = false
	})
}

func newDownloader(cl *s3.Client) *manager.Downloader {
	return manager.NewDownloader(cl, func(d *manager.Downloader) {
		d.PartSize = partSizeFor(-1)
		d.Concurrency = int(envInt("DEBEOS_AWS_CONCURRENCY", defaultConcurrency))
	})
}

// headSize returns the object's ContentLength.
func headSize(ctx context.Context, cl *s3.Client, r s3ref) (int64, error) {
	h, err := cl.HeadObject(ctx, &s3.HeadObjectInput{Bucket: &r.bucket, Key: &r.key})
	if err != nil {
		return 0, fmt.Errorf("head s3://%s/%s: %w", r.bucket, r.key, err)
	}
	return aws.ToInt64(h.ContentLength), nil
}

// verifyUploaded fails unless the object now in S3 is exactly want bytes long.
func verifyUploaded(ctx context.Context, cl *s3.Client, d s3ref, want int64) error {
	got, err := headSize(ctx, cl, d)
	if err != nil {
		return fmt.Errorf("upload not verified: %w", err)
	}
	if got != want {
		return fmt.Errorf("upload not verified: s3://%s/%s is %d bytes, sent %d", d.bucket, d.key, got, want)
	}
	return nil
}

func uploadFile(ctx context.Context, cl *s3.Client, local string, d s3ref) (int64, error) {
	f, err := os.Open(local)
	if err != nil {
		return 0, err
	}
	defer f.Close()
	fi, err := f.Stat()
	if err != nil {
		return 0, err
	}
	if fi.IsDir() {
		return 0, fmt.Errorf("%s is a directory (use s3 sync)", local)
	}
	size := fi.Size()
	if _, err := newUploader(cl, size).Upload(ctx, &s3.PutObjectInput{
		Bucket: &d.bucket, Key: &d.key, Body: f, ContentLength: aws.Int64(size),
	}); err != nil {
		return 0, err
	}
	if err := verifyUploaded(ctx, cl, d, size); err != nil {
		return 0, err
	}
	// The content pass costs a full re-read (on a c8g.2xlarge it took a 20 GB
	// upload from 208 s to 673 s), and what it guards on this side -- the bytes
	// read from a finished local file -- has not been seen to fail; the byte
	// count above always runs. DEBEOS_AWS_VERIFY=full turns it on.
	if os.Getenv("DEBEOS_AWS_VERIFY") == "full" {
		if err := verifyETag(ctx, cl, d, local); err != nil {
			return 0, fmt.Errorf("upload not verified: %w", err)
		}
	}
	return size, nil
}

func uploadOne(ctx context.Context, cl *s3.Client, local string, d s3ref) error {
	n, err := uploadFile(ctx, cl, local, d)
	if err != nil {
		return err
	}
	fmt.Printf("upload: %s -> s3://%s/%s (%d bytes)\n", local, d.bucket, d.key, n)
	return nil
}

// countingReader counts what a stream upload actually consumed, so the result
// can be checked against S3 the same way a file upload is.
type countingReader struct {
	r io.Reader
	n int64
}

func (c *countingReader) Read(p []byte) (int, error) {
	n, err := c.r.Read(p)
	c.n += int64(n)
	return n, err
}

func uploadStream(ctx context.Context, cl *s3.Client, r io.Reader, d s3ref) error {
	cr := &countingReader{r: r}
	if _, err := newUploader(cl, -1).Upload(ctx, &s3.PutObjectInput{
		Bucket: &d.bucket, Key: &d.key, Body: cr,
	}); err != nil {
		return err
	}
	if err := verifyUploaded(ctx, cl, d, cr.n); err != nil {
		return err
	}
	// Report on stderr: stdout may be the caller's data channel.
	fmt.Fprintf(os.Stderr, "upload: - -> s3://%s/%s (%d bytes)\n", d.bucket, d.key, cr.n)
	return nil
}

// downloadFile fetches s into local through a temp file in the same directory,
// renamed into place only once the byte count matches the object's size.
func downloadFile(ctx context.Context, cl *s3.Client, s s3ref, local string) (int64, error) {
	dir := filepath.Dir(local)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return 0, err
	}
	want, err := headSize(ctx, cl, s)
	if err != nil {
		return 0, err
	}
	tmp, err := os.CreateTemp(dir, "."+filepath.Base(local)+".debeos-aws-*")
	if err != nil {
		return 0, err
	}
	tmpName := tmp.Name()
	ok := false
	defer func() {
		if !ok {
			tmp.Close()
			os.Remove(tmpName)
		}
	}()
	// Preallocate the whole file before the concurrent ranged writes. On BFS a
	// write that extends a file grows it under the inode lock, drops the lock, and
	// only then zero-fills the gap between the old end and its own offset
	// (src/add-ons/kernel/file_systems/bfs/Inode.cpp:1640-1664, Inode::WriteAt ->
	// FillGapWithZeros). A part written into that gap by another goroutine in the
	// meantime is overwritten with zeros: a 20 GB download came back the right
	// size with 268104 bytes wrong (issue 1137). ftruncate zero-fills once, up
	// front (kernel_interface.cpp:913-923), so no later write extends the file.
	if want > 0 {
		if err := tmp.Truncate(want); err != nil {
			return 0, err
		}
	}
	n, err := newDownloader(cl).Download(ctx, tmp, &s3.GetObjectInput{Bucket: &s.bucket, Key: &s.key})
	if err != nil {
		return 0, err
	}
	if n != want {
		return 0, fmt.Errorf("download of s3://%s/%s is short: got %d of %d bytes", s.bucket, s.key, n, want)
	}
	if fi, err := tmp.Stat(); err != nil || fi.Size() != want {
		return 0, fmt.Errorf("download of s3://%s/%s: local file is not %d bytes", s.bucket, s.key, want)
	}
	if err := tmp.Sync(); err != nil {
		return 0, err
	}
	if err := verifyETag(ctx, cl, s, tmpName); err != nil {
		return 0, fmt.Errorf("download of s3://%s/%s not verified: %w", s.bucket, s.key, err)
	}
	// CreateTemp makes the file 0600; give it the mode os.Create would have.
	if err := tmp.Chmod(0o644); err != nil {
		return 0, err
	}
	if err := tmp.Close(); err != nil {
		return 0, err
	}
	if err := os.Rename(tmpName, local); err != nil {
		return 0, err
	}
	ok = true
	return n, nil
}

// verifyETag recomputes the object's S3 ETag from the local file and compares it
// with the one S3 reports. With SSE-S3 (every bucket here) or no encryption, an
// ETag is the MD5 of the content for a single PUT, and md5(md5(part1)||...)-N for
// an N-part upload -- so this checks every byte, both ways, with no extra API but
// one HeadObject(PartNumber=1), which yields the part count and the part size.
// SSE-KMS / SSE-C ETags are not MD5s, so the check is skipped for them, as it is
// with DEBEOS_AWS_VERIFY=0. Downloads always run it (that is where BFS loses
// data, see downloadFile); uploads only with DEBEOS_AWS_VERIFY=full.
func verifyETag(ctx context.Context, cl *s3.Client, r s3ref, local string) error {
	if os.Getenv("DEBEOS_AWS_VERIFY") == "0" {
		return nil
	}
	h, err := cl.HeadObject(ctx, &s3.HeadObjectInput{Bucket: &r.bucket, Key: &r.key, PartNumber: aws.Int32(1)})
	if err != nil {
		return fmt.Errorf("head s3://%s/%s part 1: %w", r.bucket, r.key, err)
	}
	if h.SSECustomerAlgorithm != nil || strings.HasPrefix(string(h.ServerSideEncryption), "aws:kms") {
		return nil
	}
	etag := strings.Trim(aws.ToString(h.ETag), `"`)
	parts, partSize := 0, int64(0)
	if i := strings.IndexByte(etag, '-'); i >= 0 {
		parts = int(aws.ToInt32(h.PartsCount))
		partSize = aws.ToInt64(h.ContentLength)
		if parts <= 0 || partSize <= 0 {
			return fmt.Errorf("s3://%s/%s: multipart ETag %s but no part count/size", r.bucket, r.key, etag)
		}
	}
	got, err := fileETag(local, parts, partSize)
	if err != nil {
		return err
	}
	if got != etag {
		return fmt.Errorf("content differs: local %s has ETag %s, s3://%s/%s has %s", local, got, r.bucket, r.key, etag)
	}
	return nil
}

// fileETag computes the S3 ETag a file would have: the MD5 hex of the whole file
// (parts == 0), or md5 of the concatenated per-part MD5s, "-", part count.
func fileETag(local string, parts int, partSize int64) (string, error) {
	f, err := os.Open(local)
	if err != nil {
		return "", err
	}
	defer f.Close()
	if parts == 0 {
		h := md5.New()
		if _, err := io.Copy(h, f); err != nil {
			return "", err
		}
		return hex.EncodeToString(h.Sum(nil)), nil
	}
	all := md5.New()
	for i := 0; i < parts; i++ {
		h := md5.New()
		if _, err := io.Copy(h, io.NewSectionReader(f, int64(i)*partSize, partSize)); err != nil {
			return "", err
		}
		all.Write(h.Sum(nil))
	}
	// Bytes past the last part mean the file is longer than the object.
	if fi, err := f.Stat(); err == nil && fi.Size() > int64(parts)*partSize {
		return "", fmt.Errorf("%s is longer than %d parts of %d bytes", local, parts, partSize)
	}
	return fmt.Sprintf("%s-%d", hex.EncodeToString(all.Sum(nil)), parts), nil
}

func downloadOne(ctx context.Context, cl *s3.Client, s s3ref, local string) error {
	n, err := downloadFile(ctx, cl, s, local)
	if err != nil {
		return err
	}
	fmt.Printf("download: s3://%s/%s -> %s (%d bytes)\n", s.bucket, s.key, local, n)
	return nil
}

// downloadStdout streams one object to w and fails if fewer bytes arrive than the
// object's ContentLength. Nothing but the object goes to w.
func downloadStdout(ctx context.Context, cl *s3.Client, s s3ref, w io.Writer) error {
	out, err := cl.GetObject(ctx, &s3.GetObjectInput{Bucket: &s.bucket, Key: &s.key})
	if err != nil {
		return err
	}
	defer out.Body.Close()
	n, err := io.Copy(w, out.Body)
	if err != nil {
		return err
	}
	if want := aws.ToInt64(out.ContentLength); out.ContentLength != nil && n != want {
		return fmt.Errorf("download of s3://%s/%s is short: got %d of %d bytes", s.bucket, s.key, n, want)
	}
	return nil
}

// s3 rm -----------------------------------------------------------------------

func s3rm(ctx context.Context, cl *s3.Client, args []string) error {
	if len(args) != 1 || !isS3(args[0]) {
		return errors.New("s3 rm: need one s3://bucket/key")
	}
	r, _ := parseS3(args[0])
	_, err := cl.DeleteObject(ctx, &s3.DeleteObjectInput{Bucket: &r.bucket, Key: &r.key})
	if err == nil {
		fmt.Printf("delete: s3://%s/%s\n", r.bucket, r.key)
	}
	return err
}

// s3 sync ---------------------------------------------------------------------

type syncOpts struct {
	del     bool
	filters []filterRule // ordered; last match wins (awscli semantics)
}

type filterRule struct {
	include bool
	glob    string
}

// matches applies the ordered include/exclude rules to a relative key. Default
// (no rule matches) is include, matching `aws s3 sync`.
func (o syncOpts) matches(rel string) bool {
	inc := true
	for _, r := range o.filters {
		if ok, _ := path.Match(r.glob, rel); ok {
			inc = r.include
		}
		// awscli also matches the basename for a bare pattern; approximate by
		// also testing the last path element.
		if ok, _ := path.Match(r.glob, path.Base(rel)); ok {
			inc = r.include
		}
	}
	return inc
}

func parseSyncArgs(args []string) (src, dst string, o syncOpts, err error) {
	var pos []string
	for i := 0; i < len(args); i++ {
		switch args[i] {
		case "--delete":
			o.del = true
		case "--exclude":
			if i+1 >= len(args) {
				return "", "", o, errors.New("--exclude needs a value")
			}
			o.filters = append(o.filters, filterRule{include: false, glob: args[i+1]})
			i++
		case "--include":
			if i+1 >= len(args) {
				return "", "", o, errors.New("--include needs a value")
			}
			o.filters = append(o.filters, filterRule{include: true, glob: args[i+1]})
			i++
		default:
			pos = append(pos, args[i])
		}
	}
	if len(pos) != 2 {
		return "", "", o, errors.New("s3 sync: need <src> <dst>")
	}
	return pos[0], pos[1], o, nil
}

type objMeta struct {
	size    int64
	modTime time.Time
}

func s3sync(ctx context.Context, cfg aws.Config, cl *s3.Client, args []string) error {
	src, dst, o, err := parseSyncArgs(args)
	if err != nil {
		return err
	}
	switch {
	case isS3(src) && !isS3(dst):
		return syncDown(ctx, cfg, cl, src, dst, o)
	case !isS3(src) && isS3(dst):
		return syncUp(ctx, cfg, cl, src, dst, o)
	default:
		return errors.New("s3 sync: exactly one of src/dst must be s3:// (local<->s3 only)")
	}
}

func listS3(ctx context.Context, cl *s3.Client, r s3ref) (map[string]objMeta, error) {
	prefix := strings.TrimSuffix(r.key, "/")
	if prefix != "" {
		prefix += "/"
	}
	out := map[string]objMeta{}
	p := s3.NewListObjectsV2Paginator(cl, &s3.ListObjectsV2Input{Bucket: &r.bucket, Prefix: &prefix})
	for p.HasMorePages() {
		page, err := p.NextPage(ctx)
		if err != nil {
			return nil, err
		}
		for _, obj := range page.Contents {
			key := aws.ToString(obj.Key)
			rel := strings.TrimPrefix(key, prefix)
			if rel == "" || strings.HasSuffix(rel, "/") {
				continue
			}
			out[rel] = objMeta{size: aws.ToInt64(obj.Size), modTime: aws.ToTime(obj.LastModified)}
		}
	}
	return out, nil
}

func listLocal(root string) (map[string]objMeta, error) {
	out := map[string]objMeta{}
	err := filepath.Walk(root, func(p string, fi os.FileInfo, err error) error {
		if err != nil {
			return err
		}
		if fi.IsDir() {
			return nil
		}
		rel, err := filepath.Rel(root, p)
		if err != nil {
			return err
		}
		out[filepath.ToSlash(rel)] = objMeta{size: fi.Size(), modTime: fi.ModTime()}
		return nil
	})
	if os.IsNotExist(err) {
		return out, nil
	}
	return out, err
}

// needCopy mirrors awscli's default comparator: copy if the dest is missing,
// the size differs, or the source is newer than the dest.
func needCopy(src, dst objMeta, ok bool) bool {
	if !ok {
		return true
	}
	if src.size != dst.size {
		return true
	}
	return src.modTime.After(dst.modTime)
}

func syncDown(ctx context.Context, cfg aws.Config, cl *s3.Client, src, dstDir string, o syncOpts) error {
	r, err := parseS3(src)
	if err != nil {
		return err
	}
	srcObjs, err := listS3(ctx, cl, r)
	if err != nil {
		return err
	}
	dstObjs, _ := listLocal(dstDir)
	prefix := strings.TrimSuffix(r.key, "/")
	if prefix != "" {
		prefix += "/"
	}
	var copied, deleted int
	for _, rel := range sortedKeys(srcObjs) {
		if !o.matches(rel) {
			continue
		}
		if !needCopy(srcObjs[rel], dstObjs[rel], func() bool { _, ok := dstObjs[rel]; return ok }()) {
			continue
		}
		local := filepath.Join(dstDir, filepath.FromSlash(rel))
		if _, err := downloadFile(ctx, cl, s3ref{bucket: r.bucket, key: prefix + rel}, local); err != nil {
			return err
		}
		copied++
	}
	if o.del {
		for rel := range dstObjs {
			if _, ok := srcObjs[rel]; !ok && o.matches(rel) {
				if err := os.Remove(filepath.Join(dstDir, filepath.FromSlash(rel))); err != nil {
					return err
				}
				deleted++
			}
		}
	}
	fmt.Printf("sync down: %d copied, %d deleted\n", copied, deleted)
	return nil
}

func syncUp(ctx context.Context, cfg aws.Config, cl *s3.Client, srcDir, dst string, o syncOpts) error {
	r, err := parseS3(dst)
	if err != nil {
		return err
	}
	srcObjs, err := listLocal(srcDir)
	if err != nil {
		return err
	}
	dstObjs, err := listS3(ctx, cl, r)
	if err != nil {
		return err
	}
	prefix := strings.TrimSuffix(r.key, "/")
	if prefix != "" {
		prefix += "/"
	}
	var copied, deleted int
	for _, rel := range sortedKeys(srcObjs) {
		if !o.matches(rel) {
			continue
		}
		if !needCopy(srcObjs[rel], dstObjs[rel], func() bool { _, ok := dstObjs[rel]; return ok }()) {
			continue
		}
		local := filepath.Join(srcDir, filepath.FromSlash(rel))
		if _, err := uploadFile(ctx, cl, local, s3ref{bucket: r.bucket, key: prefix + rel}); err != nil {
			return err
		}
		copied++
	}
	if o.del {
		var toDel []types.ObjectIdentifier
		for rel := range dstObjs {
			if _, ok := srcObjs[rel]; !ok && o.matches(rel) {
				k := prefix + rel
				toDel = append(toDel, types.ObjectIdentifier{Key: aws.String(k)})
			}
		}
		for i := 0; i < len(toDel); i += 1000 {
			end := i + 1000
			if end > len(toDel) {
				end = len(toDel)
			}
			out, err := cl.DeleteObjects(ctx, &s3.DeleteObjectsInput{
				Bucket: &r.bucket,
				Delete: &types.Delete{Objects: toDel[i:end], Quiet: aws.Bool(true)},
			})
			if err != nil {
				return err
			}
			// Quiet mode suppresses successes but still returns per-key Errors;
			// a batch call can succeed at the HTTP layer while every delete is
			// denied. Surface that rather than reporting a false "deleted".
			if len(out.Errors) > 0 {
				e := out.Errors[0]
				return fmt.Errorf("delete %s: %s: %s (and %d more)",
					aws.ToString(e.Key), aws.ToString(e.Code),
					aws.ToString(e.Message), len(out.Errors)-1)
			}
			deleted += end - i
		}
	}
	fmt.Printf("sync up: %d copied, %d deleted\n", copied, deleted)
	return nil
}

// ---- cloudfront --------------------------------------------------------------

func runCloudFront(ctx context.Context, args []string) error {
	if len(args) < 1 || args[0] != "create-invalidation" {
		return errors.New("cloudfront: only 'create-invalidation' is supported")
	}
	region, rest := popRegion(args[1:])
	var distID string
	var paths []string
	for i := 0; i < len(rest); i++ {
		switch {
		case rest[i] == "--distribution-id" && i+1 < len(rest):
			distID = rest[i+1]
			i++
		case strings.HasPrefix(rest[i], "--distribution-id="):
			distID = rest[i][len("--distribution-id="):]
		case rest[i] == "--paths":
			for i+1 < len(rest) && !strings.HasPrefix(rest[i+1], "--") {
				paths = append(paths, rest[i+1])
				i++
			}
		}
	}
	if distID == "" {
		return errors.New("cloudfront create-invalidation: --distribution-id required")
	}
	if len(paths) == 0 {
		paths = []string{"/*"}
	}
	cfg, err := loadConfig(ctx, region)
	if err != nil {
		return err
	}
	cl := cloudfront.NewFromConfig(cfg)
	ref := fmt.Sprintf("debeos-aws-%d", time.Now().UnixNano())
	out, err := cl.CreateInvalidation(ctx, &cloudfront.CreateInvalidationInput{
		DistributionId: &distID,
		InvalidationBatch: &cftypes.InvalidationBatch{
			CallerReference: &ref,
			Paths: &cftypes.Paths{
				Quantity: aws.Int32(int32(len(paths))),
				Items:    paths,
			},
		},
	})
	if err != nil {
		return err
	}
	fmt.Printf("invalidation: %s status=%s\n", aws.ToString(out.Invalidation.Id), aws.ToString(out.Invalidation.Status))
	return nil
}

// ---- helpers -----------------------------------------------------------------

// newS3Client builds the S3 client. DEBEOS_AWS_S3_ENDPOINT and
// DEBEOS_AWS_S3_PATH_STYLE=1 point it at a local fake S3 (main_test.go); neither
// is needed against real S3.
func newS3Client(cfg aws.Config) *s3.Client {
	return s3.NewFromConfig(cfg, func(o *s3.Options) {
		if os.Getenv("DEBEOS_AWS_S3_PATH_STYLE") == "1" {
			o.UsePathStyle = true
		}
		if ep := os.Getenv("DEBEOS_AWS_S3_ENDPOINT"); ep != "" {
			o.BaseEndpoint = aws.String(ep)
		}
	})
}

func isDir(p string) bool {
	fi, err := os.Stat(p)
	return err == nil && fi.IsDir()
}

func sortedKeys(m map[string]objMeta) []string {
	ks := make([]string, 0, len(m))
	for k := range m {
		ks = append(ks, k)
	}
	sort.Strings(ks)
	return ks
}
