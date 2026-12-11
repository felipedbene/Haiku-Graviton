package main

// Offline tests for debeos-aws: a small in-process fake S3 (path-style, plain
// HTTP) stands in for the service, so the transfer paths -- single PUT,
// multipart, ranged GET, sync -- run for real against it. Run with
// `go test ./...` on any host that can build the module (issue 1137).

import (
	"bytes"
	"context"
	"crypto/md5"
	"encoding/hex"
	"encoding/xml"
	"fmt"
	"io"
	"math/rand/v2"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"
)

type fakeS3 struct {
	mu      sync.Mutex
	objs    map[string][]byte // "bucket/key" -> bytes
	uploads map[string]map[int][]byte
	parts   map[string]int // completed key -> number of parts
	etags   map[string]string
	psizes  map[string][]int64 // multipart key -> size of each part
	nextID  int
	// Fault knobs.
	headDelta int64 // added to the size HeadObject reports
	flipOnGet bool  // corrupt one byte of every GET body (a bad local write, as on BFS)
}

func newFakeS3() *fakeS3 {
	return &fakeS3{objs: map[string][]byte{}, uploads: map[string]map[int][]byte{}, parts: map[string]int{},
		etags: map[string]string{}, psizes: map[string][]int64{}}
}

func (f *fakeS3) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	f.mu.Lock()
	defer f.mu.Unlock()
	p := strings.TrimPrefix(r.URL.Path, "/")
	bucket, key, _ := strings.Cut(p, "/")
	q := r.URL.Query()
	full := bucket + "/" + key
	body, _ := io.ReadAll(r.Body)
	switch {
	case r.Method == http.MethodGet && key == "" && q.Get("list-type") == "2":
		prefix := q.Get("prefix")
		type content struct {
			Key          string
			Size         int64
			LastModified string
		}
		var res struct {
			XMLName     xml.Name `xml:"ListBucketResult"`
			Name        string
			Prefix      string
			KeyCount    int
			IsTruncated bool
			Contents    []content
		}
		res.Name, res.Prefix = bucket, prefix
		var keys []string
		for k := range f.objs {
			if b, kk, _ := strings.Cut(k, "/"); b == bucket && strings.HasPrefix(kk, prefix) {
				keys = append(keys, kk)
			}
		}
		sort.Strings(keys)
		for _, k := range keys {
			res.Contents = append(res.Contents, content{Key: k, Size: int64(len(f.objs[bucket+"/"+k])),
				LastModified: time.Now().UTC().Format(time.RFC3339)})
		}
		res.KeyCount = len(res.Contents)
		w.Header().Set("Content-Type", "application/xml")
		xml.NewEncoder(w).Encode(res)
	case r.Method == http.MethodPost && key == "" && q.Has("delete"):
		var req struct {
			Object []struct{ Key string }
		}
		if err := xml.Unmarshal(body, &req); err != nil {
			http.Error(w, err.Error(), 400)
			return
		}
		for _, o := range req.Object {
			delete(f.objs, bucket+"/"+o.Key)
		}
		fmt.Fprint(w, `<DeleteResult></DeleteResult>`)
	case r.Method == http.MethodPost && q.Has("uploads"):
		f.nextID++
		id := fmt.Sprintf("up%d", f.nextID)
		f.uploads[id] = map[int][]byte{}
		fmt.Fprintf(w, `<InitiateMultipartUploadResult><Bucket>%s</Bucket><Key>%s</Key><UploadId>%s</UploadId></InitiateMultipartUploadResult>`, bucket, key, id)
	case r.Method == http.MethodPut && q.Get("uploadId") != "":
		n, _ := strconv.Atoi(q.Get("partNumber"))
		up, ok := f.uploads[q.Get("uploadId")]
		if !ok {
			http.Error(w, "NoSuchUpload", 404)
			return
		}
		up[n] = body
		w.Header().Set("ETag", fmt.Sprintf(`"p%d"`, n))
	case r.Method == http.MethodPost && q.Get("uploadId") != "":
		up, ok := f.uploads[q.Get("uploadId")]
		if !ok {
			http.Error(w, "NoSuchUpload", 404)
			return
		}
		var ns []int
		for n := range up {
			ns = append(ns, n)
		}
		sort.Ints(ns)
		var all []byte
		cat := md5.New()
		for _, n := range ns {
			all = append(all, up[n]...)
			d := md5.Sum(up[n])
			cat.Write(d[:])
		}
		f.store(full, all)
		f.parts[full] = len(ns)
		f.etags[full] = fmt.Sprintf("%s-%d", hex.EncodeToString(cat.Sum(nil)), len(ns))
		var sz []int64
		for _, n := range ns {
			sz = append(sz, int64(len(up[n])))
		}
		f.psizes[full] = sz
		delete(f.uploads, q.Get("uploadId"))
		fmt.Fprintf(w, `<CompleteMultipartUploadResult><Bucket>%s</Bucket><Key>%s</Key><ETag>"x"</ETag></CompleteMultipartUploadResult>`, bucket, key)
	case r.Method == http.MethodDelete && q.Get("uploadId") != "":
		delete(f.uploads, q.Get("uploadId"))
		w.WriteHeader(204)
	case r.Method == http.MethodPut:
		f.store(full, body)
		f.parts[full] = 1
		d := md5.Sum(f.objs[full])
		f.etags[full] = hex.EncodeToString(d[:])
		delete(f.psizes, full)
		w.Header().Set("ETag", `"x"`)
	case r.Method == http.MethodHead:
		b, ok := f.objs[full]
		if !ok {
			w.WriteHeader(404)
			return
		}
		size := int64(len(b)) + f.headDelta
		if sz, ok := f.psizes[full]; ok && q.Get("partNumber") != "" {
			n, _ := strconv.Atoi(q.Get("partNumber"))
			if n < 1 || n > len(sz) {
				w.WriteHeader(416)
				return
			}
			size = sz[n-1]
			w.Header().Set("x-amz-mp-parts-count", strconv.Itoa(len(sz)))
		}
		w.Header().Set("Content-Length", strconv.FormatInt(size, 10))
		w.Header().Set("Last-Modified", time.Now().UTC().Format(http.TimeFormat))
		w.Header().Set("ETag", `"`+f.etag(full)+`"`)
		w.Header().Set("x-amz-server-side-encryption", "AES256")
	case r.Method == http.MethodGet:
		b, ok := f.objs[full]
		if !ok {
			w.Header().Set("Content-Type", "application/xml")
			w.WriteHeader(404)
			fmt.Fprint(w, `<Error><Code>NoSuchKey</Code><Message>no</Message></Error>`)
			return
		}
		w.Header().Set("ETag", `"`+f.etag(full)+`"`)
		w.Header().Set("Last-Modified", time.Now().UTC().Format(http.TimeFormat))
		if f.flipOnGet && len(b) > 0 {
			b = append([]byte(nil), b...)
			b[len(b)/2] ^= 0xff
		}
		if rg := r.Header.Get("Range"); rg != "" {
			var a, z int64
			fmt.Sscanf(rg, "bytes=%d-%d", &a, &z)
			total := int64(len(b))
			if a >= total {
				w.WriteHeader(416)
				return
			}
			if z >= total {
				z = total - 1
			}
			w.Header().Set("Content-Range", fmt.Sprintf("bytes %d-%d/%d", a, z, total))
			w.Header().Set("Content-Length", strconv.FormatInt(z-a+1, 10))
			w.WriteHeader(206)
			w.Write(b[a : z+1])
			return
		}
		w.Header().Set("Content-Length", strconv.Itoa(len(b)))
		w.Write(b)
	case r.Method == http.MethodDelete:
		delete(f.objs, full)
		w.WriteHeader(204)
	default:
		http.Error(w, "unsupported "+r.Method+" "+r.URL.String(), 400)
	}
}

// etag is the object's ETag, computed for objects a test planted directly.
func (f *fakeS3) etag(full string) string {
	if e, ok := f.etags[full]; ok {
		return e
	}
	d := md5.Sum(f.objs[full])
	return hex.EncodeToString(d[:])
}

func (f *fakeS3) store(full string, b []byte) {
	f.objs[full] = append([]byte(nil), b...)
}

const mib = int64(1) << 20

func setup(t *testing.T) *fakeS3 {
	t.Helper()
	f := newFakeS3()
	srv := httptest.NewServer(f)
	t.Cleanup(srv.Close)
	for k, v := range map[string]string{
		"DEBEOS_AWS_S3_ENDPOINT":      srv.URL,
		"DEBEOS_AWS_S3_PATH_STYLE":    "1",
		"AWS_ACCESS_KEY_ID":           "AKIDTEST",
		"AWS_SECRET_ACCESS_KEY":       "secret",
		"AWS_SESSION_TOKEN":           "",
		"AWS_REGION":                  "us-east-2",
		"AWS_EC2_METADATA_DISABLED":   "true",
		"AWS_CONFIG_FILE":             filepath.Join(t.TempDir(), "none"),
		"AWS_SHARED_CREDENTIALS_FILE": filepath.Join(t.TempDir(), "none"),
		"AWS_PROFILE":                 "",
	} {
		t.Setenv(k, v)
	}
	return f
}

func randBytes(t *testing.T, n int) []byte {
	// math/rand, not crypto/rand: on Haiku arm64 a large crypto/rand read fails
	// with "invalid Argument" (Go issue 66821's fatal path), and test data needs
	// no secrecy.
	b := make([]byte, n)
	r := rand.New(rand.NewPCG(uint64(n), 1137))
	for i := range b {
		b[i] = byte(r.Uint32())
	}
	return b
}

func s3run(args ...string) error { return runS3(context.Background(), args) }

func TestCpRoundTripSinglePart(t *testing.T) {
	f := setup(t)
	dir := t.TempDir()
	src := filepath.Join(dir, "a.bin")
	data := randBytes(t, 70*1024)
	os.WriteFile(src, data, 0o644)
	if err := s3run("cp", src, "s3://b/x/a.bin"); err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(f.objs["b/x/a.bin"], data) {
		t.Fatal("uploaded bytes differ")
	}
	dst := filepath.Join(dir, "out", "a.bin")
	if err := s3run("cp", "s3://b/x/a.bin", dst); err != nil {
		t.Fatal(err)
	}
	got, _ := os.ReadFile(dst)
	if !bytes.Equal(got, data) {
		t.Fatal("downloaded bytes differ")
	}
	if fi, _ := os.Stat(dst); fi.Mode().Perm() != 0o644 {
		t.Fatalf("downloaded file mode %v, want 0644", fi.Mode().Perm())
	}
}

func TestCpMultipart(t *testing.T) {
	f := setup(t)
	dir := t.TempDir()
	src := filepath.Join(dir, "big.raw")
	data := randBytes(t, int(12*mib)+7)
	os.WriteFile(src, data, 0o644)
	if err := s3run("cp", src, "s3://b/import/"); err != nil {
		t.Fatal(err)
	}
	if f.parts["b/import/big.raw"] != 3 {
		t.Fatalf("want 3 parts, got %d", f.parts["b/import/big.raw"])
	}
	if !bytes.Equal(f.objs["b/import/big.raw"], data) {
		t.Fatal("multipart object differs")
	}
	dst := filepath.Join(dir, "back.raw")
	if err := s3run("cp", "s3://b/import/big.raw", dst); err != nil {
		t.Fatal(err)
	}
	got, _ := os.ReadFile(dst)
	if !bytes.Equal(got, data) {
		t.Fatal("ranged download differs")
	}
}

func TestDownloadSizeMismatchLeavesNoFile(t *testing.T) {
	f := setup(t)
	f.objs["b/k"] = randBytes(t, 4096)
	f.headDelta = 10
	dir := t.TempDir()
	dst := filepath.Join(dir, "k")
	err := s3run("cp", "s3://b/k", dst)
	if err == nil || !strings.Contains(err.Error(), "short") {
		t.Fatalf("want a short-download error, got %v", err)
	}
	if _, err := os.Stat(dst); !os.IsNotExist(err) {
		t.Fatal("a failed download left a file at the destination")
	}
	ents, _ := os.ReadDir(dir)
	if len(ents) != 0 {
		t.Fatalf("temp file left behind: %v", ents)
	}
}

// A download whose bytes differ from the object (same size) must fail the ETag
// check and leave nothing behind -- the BFS gap-fill race (issue 1137) produced
// exactly that: a 20 GB file of the right size with 268104 bytes zeroed.
func TestDownloadCorruptionCaught(t *testing.T) {
	for _, multipart := range []bool{false, true} {
		f := setup(t)
		dir := t.TempDir()
		src := filepath.Join(dir, "img")
		n := 4096
		if multipart {
			n = int(11 * mib)
		}
		os.WriteFile(src, randBytes(t, n), 0o644)
		if err := s3run("cp", src, "s3://b/img"); err != nil {
			t.Fatal(err)
		}
		if multipart != strings.Contains(f.etags["b/img"], "-") {
			t.Fatalf("multipart=%v but ETag %s", multipart, f.etags["b/img"])
		}
		f.flipOnGet = true
		dst := filepath.Join(dir, "out", "img")
		err := s3run("cp", "s3://b/img", dst)
		if err == nil || !strings.Contains(err.Error(), "content differs") {
			t.Fatalf("multipart=%v: want an ETag mismatch, got %v", multipart, err)
		}
		if _, err := os.Stat(dst); !os.IsNotExist(err) {
			t.Fatal("a corrupt download was left at the destination")
		}
	}
}

func TestFileETagMatchesS3Rule(t *testing.T) {
	p := filepath.Join(t.TempDir(), "f")
	data := randBytes(t, 12)
	os.WriteFile(p, data, 0o644)
	whole := md5.Sum(data)
	if got, _ := fileETag(p, nil); got != hex.EncodeToString(whole[:]) {
		t.Fatalf("single-part ETag %s", got)
	}
	a, b := md5.Sum(data[:5]), md5.Sum(data[5:10])
	c := md5.Sum(data[10:])
	cat := md5.Sum(append(append(a[:], b[:]...), c[:]...))
	if got, _ := fileETag(p, []int64{5, 5, 2}); got != hex.EncodeToString(cat[:])+"-3" {
		t.Fatalf("multipart ETag %s", got)
	}
	if _, err := fileETag(p, []int64{5, 5}); err == nil {
		t.Fatal("a file longer than its parts was accepted")
	}
}

// An object whose parts are not all the same size (UploadPartCopy, other
// clients) must still download and verify: each part's size is read from S3,
// not assumed from part 1.
func TestDownloadUnevenParts(t *testing.T) {
	f := setup(t)
	data := randBytes(t, int(14*mib))
	sizes := []int64{6 * mib, 5 * mib, 3 * mib} // part 2 smaller than part 1
	cat := md5.New()
	var off int64
	for _, n := range sizes {
		d := md5.Sum(data[off : off+n])
		cat.Write(d[:])
		off += n
	}
	f.objs["b/uneven"] = data
	f.parts["b/uneven"] = len(sizes)
	f.psizes["b/uneven"] = sizes
	f.etags["b/uneven"] = hex.EncodeToString(cat.Sum(nil)) + "-3"
	dst := filepath.Join(t.TempDir(), "uneven")
	if err := s3run("cp", "s3://b/uneven", dst); err != nil {
		t.Fatalf("uneven-part object refused: %v", err)
	}
	got, _ := os.ReadFile(dst)
	if !bytes.Equal(got, data) {
		t.Fatal("uneven-part download differs")
	}
}

func TestSyncUpDown(t *testing.T) {
	f := setup(t)
	src := t.TempDir()
	os.MkdirAll(filepath.Join(src, "sub"), 0o755)
	os.WriteFile(filepath.Join(src, "a.hpkg"), []byte("aaa"), 0o644)
	os.WriteFile(filepath.Join(src, "sub", "b.hpkg"), []byte("bbbb"), 0o644)
	os.WriteFile(filepath.Join(src, "skip.log"), []byte("x"), 0o644)
	if err := s3run("sync", src, "s3://b/pool", "--exclude", "*.log"); err != nil {
		t.Fatal(err)
	}
	if string(f.objs["b/pool/sub/b.hpkg"]) != "bbbb" || f.objs["b/pool/skip.log"] != nil {
		t.Fatalf("sync up wrong: %v", keysOf(f))
	}
	f.objs["b/pool/stale.hpkg"] = []byte("old")
	if err := s3run("sync", src, "s3://b/pool/", "--delete", "--exclude", "*.log"); err != nil {
		t.Fatal(err)
	}
	if _, ok := f.objs["b/pool/stale.hpkg"]; ok {
		t.Fatal("--delete did not prune")
	}
	dst := t.TempDir()
	if err := s3run("sync", "s3://b/pool", dst); err != nil {
		t.Fatal(err)
	}
	got, _ := os.ReadFile(filepath.Join(dst, "sub", "b.hpkg"))
	if string(got) != "bbbb" {
		t.Fatal("sync down wrong")
	}
}

func TestParseHelpers(t *testing.T) {
	if _, err := parseS3("s3:///k"); err == nil {
		t.Fatal("empty bucket accepted")
	}
	r, rest := popRegion([]string{"cp", "--region", "eu-west-1", "a", "b"})
	if r != "eu-west-1" || strings.Join(rest, " ") != "cp a b" {
		t.Fatalf("popRegion: %q %q", r, rest)
	}
	o := syncOpts{filters: []filterRule{{false, "*"}, {true, "*.hpkg"}}}
	if !o.matches("x/y.hpkg") || o.matches("x/y.txt") {
		t.Fatal("filter order (last match wins) broken")
	}
}

func keysOf(f *fakeS3) []string {
	var ks []string
	for k := range f.objs {
		ks = append(ks, k)
	}
	sort.Strings(ks)
	return ks
}
