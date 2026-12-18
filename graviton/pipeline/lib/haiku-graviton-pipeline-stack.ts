import * as cdk from 'aws-cdk-lib';
import { Construct } from 'constructs';
import * as codebuild from 'aws-cdk-lib/aws-codebuild';
import * as codepipeline from 'aws-cdk-lib/aws-codepipeline';
import * as cpactions from 'aws-cdk-lib/aws-codepipeline-actions';
import * as ec2 from 'aws-cdk-lib/aws-ec2';
import * as iam from 'aws-cdk-lib/aws-iam';
import * as s3 from 'aws-cdk-lib/aws-s3';
import * as ssm from 'aws-cdk-lib/aws-ssm';
import * as logs from 'aws-cdk-lib/aws-logs';
import {
  HaikuPipelineConfig, regionalName,
  NATIVE_BUILDER_TYPES, NATIVE_BUILDER_DISK_GIB,
  NATIVE_BUILDER_DISK_IOPS, NATIVE_BUILDER_DISK_MBPS,
} from './config';

/** The tag key that marks a snapshot as the native parity gate's own (issue 1133). */
export const PARITY_MARKER_KEY = 'parity-reference';

export interface HaikuGravitonPipelineStackProps extends cdk.StackProps {
  readonly config: HaikuPipelineConfig;
  /**
   * Build the TEST-ONLY "oven" variant: Source -> CrossBuild -> Register -> Test
   * and nothing after it.
   *
   * This is a STRUCTURAL guarantee, not a policy or a convention. When set:
   *   - the Promote PipelineProject is never constructed, so there is no
   *     `<prefix>-promote` CodeBuild project to start;
   *   - there is no Approve (ManualApproval) action, so there is no approval
   *     token for anything to consume;
   *   - every CodeBuild role in the stack carries an explicit DENY on
   *     ec2:CreateTags/ec2:DeleteTags for the `canonical` tag key and on
   *     ssm:PutParameter, so even a role that is later widened by mistake --
   *     or a compromised build -- cannot move canonical. An explicit Deny
   *     cannot be overridden by any Allow.
   *
   * Why structural rather than gated: an approval token read out of
   * `get-pipeline-state` once belonged to a STALE PARKED execution and promoted
   * a three-day-old AMI instead of the intended build. A pipeline with no
   * Approve and no Promote cannot have that failure mode at all, which is what
   * makes it safe to run unattended and repeatedly.
   *
   * The AMI it produces is still a FIRST-CLASS promotion candidate: it carries
   * `candidate=true` plus full provenance and its perf-gate result, and
   * `graviton/scripts/haiku-canonical promote <ami-id>` adopts it unchanged.
   * The oven cannot promote; the image it bakes can be promoted, by a human,
   * out of band. That is the point -- you pick the best already-tested image
   * instead of starting a fresh hour-long bake to reach an Approve gate.
   *
   * @default false
   */
  readonly testOnly?: boolean;

  /**
   * Add the NATIVE bake path (issue 1133, phase 2): bake @minimum-mmc on a
   * DeBeOS builder launched from the pinned builder AMI, gate it on
   * haiku-image-parity against the CodeBuild cross-build of the same commit, and
   * register the NATIVE image.
   *
   * Off, the stack is exactly what it was (a jest golden test holds the trunk
   * template byte-for-byte). On, the pipeline becomes
   *   Source -> Build{CrossBuild || NativeBake} -> Parity -> Register(native) -> Test [...]
   * and the CodeBuild cross-build stays in it as the parity reference and the
   * fallback: turning the flag off again is the rollback, and needs nothing else.
   *
   * bin/pipeline.ts turns it on for the oven only; see nativeBakeFor in config.ts.
   *
   * @default false
   */
  readonly nativeBake?: boolean;
}

/**
 * The Haiku-on-Graviton arm64 AMI bake pipeline.
 *
 * Stages (all shell logic is the existing vendored recipe, invoked by thin
 * buildspecs under graviton/pipeline/buildspecs):
 *
 *   Source       GitHub fork/branch (this Haiku tree) via CodeConnections.
 *   CrossBuild   CodeBuild (arm64/Graviton): configure --build-cross-tools,
 *                build-openssh-arm64.sh, inject UserBuildConfig, jam
 *                @minimum-mmc, then make-gpt-image.sh -> haiku-ec2.raw.
 *   Register     CodeBuild: upload raw to S3, ec2 import-snapshot, poll,
 *                register-image (arm64/uefi/ena/hvm/xvda), tag as a candidate
 *                (canonical is NOT set here). Exports AMI_ID.
 *   Test         CodeBuild: self-provision an ephemeral, bootstrapped Ubuntu
 *                arm64 peer, boot the candidate on a real c7g.large, measure
 *                throughput between them over SSM, then stop and start the
 *                candidate and require sshd to answer again. Fails unless it
 *                boots, negotiates MTU 9001, clears both throughput floors and
 *                survives the power cycle. Both ephemeral instances (candidate
 *                and peer) are always torn down.
 *   Approve      Manual approval gate — canonical promotion happens only after
 *                a human approves, now with the Test stage's measurements in
 *                hand rather than a promise that someone checked out of band.
 *   Promote      CodeBuild: graviton/scripts/haiku-canonical promote <AMI_ID>,
 *                enforcing the single-canonical invariant.
 *
 * With `testOnly` (the "oven"), the last two stages do not exist and the stack
 * builds no Promote project — see {@link HaikuGravitonPipelineStackProps.testOnly}.
 */
export class HaikuGravitonPipelineStack extends cdk.Stack {
  constructor(scope: Construct, id: string, props: HaikuGravitonPipelineStackProps) {
    super(scope, id, props);
    const cfg = props.config;
    const testOnly = props.testOnly ?? false;
    const nativeBake = props.nativeBake ?? false;

    // ---------------------------------------------------------------------
    // Work bucket: raw disk image (import-snapshot source) + cross-tools cache.
    // The pre-existing `vmimport` role is granted read on the import/ prefix by a
    // bucket policy below, so no out-of-band authorization is needed. Deterministic
    // name optional.
    // ---------------------------------------------------------------------
    const workBucket = new s3.Bucket(this, 'WorkBucket', {
      bucketName: cfg.workBucketName || undefined,
      blockPublicAccess: s3.BlockPublicAccess.BLOCK_ALL,
      encryption: s3.BucketEncryption.S3_MANAGED,
      enforceSSL: true,
      versioned: false,
      removalPolicy: cdk.RemovalPolicy.RETAIN,
      lifecycleRules: [
        // Raw images are large and disposable once the AMI is registered.
        { prefix: 'import/', expiration: cdk.Duration.days(14) },
      ],
    });

    const IMPORT_PREFIX = 'import';
    const CACHE_PREFIX = 'cache';

    // Let EC2's import-snapshot read the raw image out of this bucket.
    //
    // ec2:ImportSnapshot runs as the account's pre-existing `vmimport` service
    // role, which needs s3:GetObject on the import/ prefix. That used to be an
    // out-of-band step: authorize each new work bucket by hand on the vmimport
    // role. It was the standing footgun of duplicating this pipeline, because a
    // CDK-auto-named bucket gets a FRESH random suffix on every re-create, so a
    // redeployed variant silently pointed at an unauthorized bucket and only
    // failed later, inside Register, as an opaque ImportSnapshot denial.
    //
    // Granted here as a BUCKET policy rather than by mutating the shared role:
    // the grant then lives and dies with the bucket, several variant stacks can
    // never conflict over one role's inline policies, and it cannot be silently
    // dropped the way a grant onto a CDK-imported (immutable) role can be. Same
    // account, so a resource policy alone is sufficient authorization.
    workBucket.addToResourcePolicy(new iam.PolicyStatement({
      sid: 'AllowVmimportReadRawImage',
      principals: [new iam.ArnPrincipal(
        `arn:aws:iam::${cdk.Stack.of(this).account}:role/vmimport`)],
      actions: ['s3:GetObject'],
      resources: [workBucket.arnForObjects(`${IMPORT_PREFIX}/*`)],
    }));
    workBucket.addToResourcePolicy(new iam.PolicyStatement({
      sid: 'AllowVmimportBucketMetadata',
      principals: [new iam.ArnPrincipal(
        `arn:aws:iam::${cdk.Stack.of(this).account}:role/vmimport`)],
      actions: ['s3:GetBucketLocation', 's3:ListBucket'],
      resources: [workBucket.bucketArn],
    }));

    // ---------------------------------------------------------------------
    // Common build environment: arm64 Ubuntu 24.04 (matches the validated bake
    // host). The cross-build needs a big box; the register/promote steps do not.
    // ---------------------------------------------------------------------
    const buildEnvironment: codebuild.BuildEnvironment = {
      buildImage: codebuild.LinuxArmBuildImage.fromDockerRegistry(cfg.buildImage),
      computeType: cfg.buildComputeType as codebuild.ComputeType,
      privileged: false,
    };
    const smallArmEnvironment: codebuild.BuildEnvironment = {
      buildImage: codebuild.LinuxArmBuildImage.AMAZON_LINUX_2_STANDARD_3_0,
      computeType: codebuild.ComputeType.SMALL,
      privileged: false,
    };
    // Register uploads the ~20 GiB raw image and is bandwidth-bound on it: the
    // upload measured ~1.1 Gbps on SMALL, which is that container's network
    // baseline (s5cmd's parallel multipart made no difference, so it is not
    // client serialization -- issue #152). A larger compute type raises the
    // network baseline, so Register gets its OWN environment rather than the
    // shared SMALL one. PerfTest and Promote keep smallArmEnvironment: they do
    // control-plane calls only and no bulk transfer, so a bigger box would just
    // cost more for nothing. Default LARGE; tunable via haiku:registerComputeType.
    const registerArmEnvironment: codebuild.BuildEnvironment = {
      buildImage: codebuild.LinuxArmBuildImage.AMAZON_LINUX_2_STANDARD_3_0,
      computeType: cfg.registerComputeType as codebuild.ComputeType,
      privileged: false,
    };

    const commonEnvVars: Record<string, codebuild.BuildEnvironmentVariable> = {
      AWS_DEFAULT_REGION: { value: cfg.region },
      HAIKU_REVISION: { value: cfg.haikuRevision },
      HG_SSH_DIR: { value: '/opt/haiku/ssh' },
      WORK_BUCKET: { value: workBucket.bucketName },
      IMPORT_PREFIX: { value: IMPORT_PREFIX },
      CACHE_PREFIX: { value: CACHE_PREFIX },
      BUILDTOOLS_REPO: { value: cfg.buildtoolsRepo },
      BUILDTOOLS_BRANCH: { value: cfg.buildtoolsBranch },
      HAIKU_ON_EC2_REPO: { value: cfg.haikuOnEc2Repo },
      HAIKU_ON_EC2_BRANCH: { value: cfg.haikuOnEc2Branch },
      ROOT_VOLUME_BYTES: { value: cfg.rootVolumeBytes },
      AMI_NAME_PREFIX: { value: cfg.amiNamePrefix },
      // Which lane baked this image. `oven` makes the Register stage add an
      // additive `oven=true` tag; `trunk` adds nothing. The image is tagged
      // `candidate=true` either way -- an oven image is a first-class promotion
      // candidate and `haiku-canonical promote` must accept it unchanged. The
      // extra tag exists for SELECTABILITY (and targeted reaping via
      // `haiku-canonical prune --tag oven=true`), never for exclusion.
      HG_BAKE_LANE: { value: testOnly ? 'oven' : 'trunk' },
    };

    // ---------------------------------------------------------------------
    // Stage 1 project: cross-build. Its role only needs the work bucket (for
    // the cross-tools cache) plus logs — it does no AWS control-plane work.
    // ---------------------------------------------------------------------
    const crossBuild = new codebuild.PipelineProject(this, 'CrossBuild', {
      projectName: `${cfg.amiNamePrefix}-cross-build`,
      environment: buildEnvironment,
      timeout: cdk.Duration.hours(6), // cross-tools ~1h + two jam passes.
      environmentVariables: commonEnvVars,
      buildSpec: codebuild.BuildSpec.fromSourceFilename('graviton/pipeline/buildspecs/cross-build.yml'),
      logging: {
        cloudWatch: {
          logGroup: new logs.LogGroup(this, 'CrossBuildLogs', {
            retention: logs.RetentionDays.ONE_MONTH,
            removalPolicy: cdk.RemovalPolicy.DESTROY,
          }),
        },
      },
    });
    workBucket.grantReadWrite(crossBuild, `${CACHE_PREFIX}/*`);
    // Read-only on the optional hpkg pool: the natively-built local packages
    // (translator/webkit build-feature hpkgs + the Rust toolchain) that
    // cross-build.yml syncs to HG_POOL_DIR and stages so jam turns those
    // features on. Populated out-of-band into s3://<workBucket>/hpkg-pool/;
    // absent -> the bake stays SSH-only. Read-only: the pool is an input.
    workBucket.grantRead(crossBuild, 'hpkg-pool/*');

    // ---------------------------------------------------------------------
    // Stage 2 project: import + register. Least-privilege EC2 for the disk
    // import / AMI registration / candidate tagging only. No canonical here.
    // ---------------------------------------------------------------------
    const register = new codebuild.PipelineProject(this, 'RegisterImage', {
      projectName: `${cfg.amiNamePrefix}-register`,
      environment: registerArmEnvironment,
      timeout: cdk.Duration.hours(2), // import-snapshot conversion dominates.
      environmentVariables: commonEnvVars,
      buildSpec: codebuild.BuildSpec.fromSourceFilename('graviton/pipeline/buildspecs/register-image.yml'),
      logging: {
        cloudWatch: {
          logGroup: new logs.LogGroup(this, 'RegisterLogs', {
            retention: logs.RetentionDays.ONE_MONTH,
            removalPolicy: cdk.RemovalPolicy.DESTROY,
          }),
        },
      },
    });
    workBucket.grantReadWrite(register, `${IMPORT_PREFIX}/*`);

    const regionCondition = { StringEquals: { 'aws:RequestedRegion': cfg.region } };

    // Disk import + registration. These EC2 actions do not support
    // resource-level scoping; constrain to the target region instead.
    register.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'ImportAndRegister',
        actions: [
          'ec2:ImportSnapshot',
          'ec2:DescribeImportSnapshotTasks',
          'ec2:DescribeSnapshots',
          'ec2:DescribeImages',
          'ec2:RegisterImage',
        ],
        resources: ['*'],
        conditions: regionCondition,
      }),
    );
    // ec2:ImportSnapshot hands the vmimport role to the VM Import/Export service
    // (vmie.amazonaws.com), so the caller needs iam:PassRole on it -- the vmimport
    // bucket policy only authorizes S3 reads and does not cover passing the role.
    register.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'PassVmimportRole',
        actions: ['iam:PassRole'],
        resources: [`arn:aws:iam::${cdk.Stack.of(this).account}:role/vmimport`],
        conditions: { StringEquals: { 'iam:PassedToService': 'vmie.amazonaws.com' } },
      }),
    );
    // Tagging: scope to the register region and to snapshot/image creation.
    register.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'TagCandidateResources',
        actions: ['ec2:CreateTags'],
        resources: ['*'],
        conditions: regionCondition,
      }),
    );

    // ---------------------------------------------------------------------
    // Dedicated least-privilege role + instance profile for the self-provisioned
    // perf-gate peer. This is deliberately NOT a broad shared role: the peer is an
    // ephemeral Ubuntu box the gate launches, so it gets exactly the four things
    // its first-boot bootstrap and the gate need and nothing else --
    //   - AmazonSSMManagedInstanceCore, so it registers as an SSM node and ssm-run
    //     can drive it (it is the traffic peer and the driver of every check);
    //   - read on the ONE Secrets Manager secret holding baron's private ssh key
    //     (the wildcard suffix is unavoidable: Secrets Manager appends a 6-char
    //     random suffix to the secret's ARN);
    //   - read on the ONE nettput tools object it copies at boot;
    //   - write on the ssm-out prefix, because ssm-run routes command output
    //     through s3://<ssmOutBucket>/ssm-out/* using the *instance's* role -- the
    //     inline SSM output is truncated at 24 KB, so without this the gate would
    //     silently fall back to a truncated copy.
    // The gate resolves the peer's Ubuntu AMI from a public SSM parameter, so no
    // AMI read grant is needed here.
    const peerRole = new iam.Role(this, 'PerfGatePeerRole', {
      // IAM names are account-global: suffixed outside the home region so a
      // second region's copy of this pipeline does not collide with the first.
      roleName: regionalName(`${cfg.amiNamePrefix}-perf-gate-peer`, cfg.region),
      assumedBy: new iam.ServicePrincipal('ec2.amazonaws.com'),
      managedPolicies: [
        iam.ManagedPolicy.fromAwsManagedPolicyName('AmazonSSMManagedInstanceCore'),
      ],
    });
    peerRole.addToPolicy(
      new iam.PolicyStatement({
        sid: 'FetchBaronSshKey',
        actions: ['secretsmanager:GetSecretValue'],
        resources: [
          `arn:aws:secretsmanager:${cfg.region}:${cfg.account}:secret:haiku-graviton/baron-ssh-key-*`,
        ],
      }),
    );
    peerRole.addToPolicy(
      new iam.PolicyStatement({
        sid: 'FetchNettputPeerScript',
        actions: ['s3:GetObject'],
        resources: [`arn:aws:s3:::${cfg.ssmOutBucketName}/tools/*`],
      }),
    );
    peerRole.addToPolicy(
      new iam.PolicyStatement({
        sid: 'WriteSsmCommandOutput',
        actions: ['s3:PutObject'],
        resources: [`arn:aws:s3:::${cfg.ssmOutBucketName}/ssm-out/*`],
      }),
    );
    const peerProfileName = regionalName(`${cfg.amiNamePrefix}-perf-gate-peer`, cfg.region);
    const peerProfile = new iam.CfnInstanceProfile(this, 'PerfGatePeerProfile', {
      instanceProfileName: peerProfileName,
      roles: [peerRole.roleName],
    });

    // ---------------------------------------------------------------------
    // Stage 3 project: hardware regression gate. Self-provisions an ephemeral,
    // bootstrapped Ubuntu arm64 peer, boots the candidate AMI on a real Graviton
    // instance, measures throughput between them over SSM, then stops and starts
    // the candidate and requires sshd to answer again. Fails the pipeline if the
    // image does not boot, does not negotiate jumbo, has lost a large fraction of
    // its throughput, or does not survive a power cycle.
    //
    // The stop/start case was added after a data-loss bug shipped straight past
    // the throughput-only version of this gate: the image measured perfectly and
    // then could not survive being stopped, because the kernel's page writer
    // never flushed a short modified-page queue and the sshd host key came back
    // present-but-zeroed. Anything measured on a machine that never went down is
    // blind to whether the writes reached the disk.
    //
    // Before this stage existed the approval gate could only mean "I tested this
    // out of band and I vouch for it" -- nothing in the pipeline knew whether the
    // image worked. It sits before Approve so a human is deciding with numbers.
    // ---------------------------------------------------------------------
    // ---------------------------------------------------------------------
    // Perf-gate test network.
    //
    // This used to be two hardcoded ids in config.ts pointing at a hand-made
    // subnet and security group. The VPC consolidation onto BuildVpc deleted that
    // VPC and both ids went stale, which broke the Test stage on EVERY pipeline --
    // and it broke it the expensive way: `InvalidSubnetID.NotFound` surfaces after
    // CrossBuild and Register have already spent ~25 minutes. Own the network here
    // instead, so it cannot be deleted out from under the pipeline and a VPC change
    // cannot leave another dangling id.
    //
    // The subnet is resolved from BuildVpc by NAME rather than id. Private with
    // egress: the peer needs Secrets Manager, S3 and SSM, all of which the VPC's
    // NAT and gateway endpoint already serve -- a public IP buys nothing and the
    // gate reads the candidate's console over the EC2 API, not the network.
    // ---------------------------------------------------------------------
    const buildVpc = ec2.Vpc.fromLookup(this, 'BuildVpc', {
      vpcName: cfg.testVpcName,
    });

    const testSg = new ec2.SecurityGroup(this, 'PerfGateTestSg', {
      vpc: buildVpc,
      description:
        'Perf-gate: peer + candidate. Self-referencing so the peer can drive the ' +
        'candidate; owned by this stack so it cannot be deleted out from under the gate.',
      allowAllOutbound: true,
    });
    // Peer -> candidate. The gate's readiness check, every measurement and the
    // stop/start verification are all `ssh baron@<candidate>` from the peer, so
    // without an intra-SG rule the whole stage fails on a connection timeout.
    // Note BuildVpc's BuilderSg deliberately allows :22 only from the EICE SG,
    // which is why it cannot be reused here.
    testSg.addIngressRule(testSg, ec2.Port.tcp(22),
      'peer drives the candidate over ssh');
    // nettput: 5301 is the shared default, 5302-5310 give one port per concurrent
    // agent so parallel gates cannot collide on a listener.
    testSg.addIngressRule(testSg, ec2.Port.tcpRange(5301, 5310),
      'nettput throughput peer ports');
    // Distinguishes "no ICMP at all" (NIC gone) from "ICMP fine, :22 accepts, no
    // banner" (the page-writer starvation signature). The gate reports a cause, so
    // it has to be able to measure the difference rather than infer it.
    testSg.addIngressRule(testSg, ec2.Port.allIcmp(),
      'reachability probe: separates a dead NIC from a stalled userland');

    const testSecurityGroupId = cfg.testSecurityGroupId || testSg.securityGroupId;

    // The subnet is resolved by haiku-perf-gate at RUNTIME from BuildVpc by name
    // (the script's ~L163 block; the role below grants ec2:DescribeVpcs/Subnets for
    // it). So HG_TEST_SUBNET is passed EMPTY unless an operator pins a one-off run
    // via cfg.testSubnetId -- do NOT bake a synth-resolved id into it. Baking one in
    // is exactly what broke the Test stage in #215: a concrete id is frozen into the
    // deployed CodeBuild env until the next redeploy, and CDK's VPC-lookup context
    // cache can carry a since-deleted subnet across synths, so a VPC consolidation
    // left a dead id that only failed ~25 min into every bake at run-instances.
    // Resolving at runtime cannot go stale -- each run picks a currently-live subnet.
    //
    // The output below is informational only (the subnet CDK would pick at synth);
    // the gate re-resolves at runtime, so it is a hint for operators, not the value
    // actually used.
    const synthResolvedSubnetId = cfg.testSubnetId
      || buildVpc.selectSubnets({ subnetType: ec2.SubnetType.PRIVATE_WITH_EGRESS })
        .subnetIds[0];
    new cdk.CfnOutput(this, 'PerfGateTestSubnetId', {
      value: synthResolvedSubnetId,
      description:
        'Reference subnet CDK resolves at synth. Unless HG_TEST_SUBNET is pinned, '
        + 'the perf-gate re-resolves a Private subnet in BuildVpc at runtime.',
    });
    new cdk.CfnOutput(this, 'PerfGateTestSecurityGroupId', {
      value: testSecurityGroupId,
      description: 'Self-referencing SG for the perf-gate peer + candidate.',
    });

    const perfTest = new codebuild.PipelineProject(this, 'PerfTest', {
      projectName: `${cfg.amiNamePrefix}-perf-test`,
      environment: smallArmEnvironment,
      // One gate at a time per pipeline. The gate is a MEASUREMENT: it launches a
      // candidate and an ephemeral peer and pushes traffic between them, so a
      // second gate running beside it doubles the instances competing for the
      // same network and can push receive below the floor on an image that is
      // fine. The first two oven bakes did exactly that -- 75s of overlap,
      // receive 2662 vs 4718 Mbit/s for the same commit, one tagged
      // perf-gate=fail. A false `fail` is worse than a slow gate: it makes a good
      // image look unpromotable.
      //
      // This bounds the pipeline's OWN gates, not gates in a sibling oven. Scaling
      // out by replicating ovens can still put two gates in the air at once, and
      // that is deliberately not solved here -- it needs a shared lock or a
      // pre-measurement check for sibling gate instances, and the contention
      // mechanism is not yet proven (see the note on executionMode).
      concurrentBuildLimit: 1,
      // Measured: a passing run is ~2.5 min (boot, two runs per direction, a
      // 32 s clean stop, then a second boot), against ~90 s before the stop/start
      // check. A run that fails the stop/start is ~14 min, because it spends the
      // full ACPI grace period stopping and then the whole sshd budget waiting for
      // a node that will never answer. The cycle is what costs the minutes and
      // there is no way to shorten it.
      //
      // 75 min rather than something snug, because every wait in haiku-perf-gate
      // is bounded by an explicit budget and those budgets add up to a ~46 min
      // ceiling (420 boot + 900 measure + 600 stop + 300 start + 420 boot again +
      // 90 cleanup). The timeout must sit above the script's own ceiling: if
      // CodeBuild kills the container first, the EXIT trap never runs and the
      // ephemeral instance leaks, which is exactly what the trap exists to
      // prevent. Better to let the script fail on its own terms and clean up.
      timeout: cdk.Duration.minutes(75),
      environmentVariables: {
        ...commonEnvVars,
        AWS_REGION: { value: cfg.region },
        // No persistent builder any more: leave HG_BUILDER_INSTANCE unset so the
        // gate self-provisions an ephemeral Ubuntu arm64 peer, bootstraps it, drives
        // it over SSM, and terminates it on exit (see graviton/scripts/haiku-perf-gate).
        // The peer is launched with the dedicated least-priv profile defined above,
        // its AMI resolved from a public Canonical SSM param, and it fetches the
        // baron key + nettput script from Secrets Manager and this bucket at boot.
        HG_PEER_INSTANCE_PROFILE: { value: peerProfileName },
        HG_PEER_AMI_PARAM: { value: cfg.peerAmiParam },
        HG_TOOLS_S3: { value: `s3://${cfg.ssmOutBucketName}/tools/nettput-peer.py` },
        // Empty by default => haiku-perf-gate resolves the subnet from BuildVpc at
        // runtime, so a deleted subnet can never linger in the deployed env (#215).
        // Only a deliberate cfg.testSubnetId override is passed through.
        HG_TEST_SUBNET: { value: cfg.testSubnetId },
        HG_TEST_SG: { value: testSecurityGroupId },
        HG_TEST_TYPE: { value: cfg.testInstanceType },
        HG_TEST_KEY: { value: cfg.testKeyName },
        HG_MIN_RX_MBPS: { value: cfg.minReceiveMbps },
        HG_MIN_TX_MBPS: { value: cfg.minTransmitMbps },
        // Budget the gate waits for the self-provisioned Ubuntu peer to finish its
        // first-boot bootstrap and answer over SSM. The gate's default of 300s is
        // too tight: a clean peer bootstraps in ~35s, but some boots run long on
        // dpkg-lock / apt-daily contention and blew past 300s, flaking the Test
        // stage twice (#270). 900s absorbs that variance and still sits well under
        // the project timeout. Declared here so it survives a redeploy -- it was
        // being hand-set on the CodeBuild project via update-project, which a
        // `cdk deploy` would silently revert to 300s (the drift #270 codifies).
        HG_BUILDER_WAIT_SECS: { value: '900' },
      },
      buildSpec: codebuild.BuildSpec.fromSourceFilename('graviton/pipeline/buildspecs/perf-test.yml'),
      logging: {
        cloudWatch: {
          logGroup: new logs.LogGroup(this, 'PerfTestLogs', {
            retention: logs.RetentionDays.ONE_MONTH,
            removalPolicy: cdk.RemovalPolicy.DESTROY,
          }),
        },
      },
    });
    // ssm-run routes command output through S3 because inline SSM output is
    // truncated at 24 KB. That object is written by the *builder's* instance
    // role, not by this project, and that role is scoped to exactly one bucket --
    // so the gate must read from that bucket rather than from the pipeline's work
    // bucket. Granting the work bucket instead would leave the gate silently
    // falling back to the truncated inline copy.
    const ssmOutBucket = s3.Bucket.fromBucketName(
      this, 'SsmOutBucket', cfg.ssmOutBucketName);
    ssmOutBucket.grantRead(perfTest, 'ssm-out/*');

    // Launch and describe ephemeral instances. The gate now launches TWO: the
    // candidate (from the AMI under test) and its own peer/driver (a bootstrapped
    // Ubuntu arm64 box), because the shared persistent builder was terminated and
    // there is no longer one to lean on. RunInstances does not usefully support
    // resource-level scoping for a freshly created instance, so constrain by
    // region and rely on the terminate policy below being narrow (tag-scoped to
    // exactly the two Names this gate uses).
    perfTest.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'LaunchEphemeralTestInstances',
        actions: [
          'ec2:RunInstances',
          'ec2:DescribeInstances',
          'ec2:DescribeImages',
          'ec2:CreateTags',
          // Read-only network lookups the gate needs BEFORE it launches anything:
          // resolving the test subnet from the VPC by name when HG_TEST_SUBNET is
          // unset, and its preflight that the subnet/SG still exist. Without these
          // the resolution path cannot run at all, and the preflight sees
          // AccessDenied -- which it must not mistake for "deleted" (it did once,
          // and failed the stage on a perfectly healthy subnet).
          'ec2:DescribeVpcs',
          'ec2:DescribeSubnets',
          'ec2:DescribeSecurityGroups',
        ],
        resources: ['*'],
        conditions: regionCondition,
      }),
    );
    // The peer's Ubuntu arm64 AMI id is resolved at runtime from Canonical's public
    // SSM parameter rather than hardcoded. Public parameters live under the `aws`
    // service namespace with no account id in the ARN, so this is scoped to that
    // one public parameter path (empty account field is intentional).
    perfTest.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'ReadPeerAmiParam',
        actions: ['ssm:GetParameter'],
        resources: [
          `arn:aws:ssm:${cfg.region}::parameter${cfg.peerAmiParam}`,
        ],
      }),
    );
    // The peer carries the dedicated least-priv instance profile created above, and
    // attaching a profile at RunInstances requires iam:PassRole on the role inside
    // it. Scoped to exactly that role (whose ARN we hold directly, so no name-shape
    // assumption is needed) and constrained to being passed to EC2.
    perfTest.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'PassPeerInstanceProfileRole',
        actions: ['iam:PassRole'],
        resources: [peerRole.roleArn],
        conditions: {
          StringEquals: { 'iam:PassedToService': 'ec2.amazonaws.com' },
        },
      }),
    );
    // Termination is restricted to instances this gate created: both the
    // candidate (Name=haiku-perf-gate) and the self-provisioned peer
    // (Name=haiku-perf-gate-peer). A StringEquals list is an OR, so this still
    // grants terminate on nothing else. Without the ephemeral+Name condition an
    // unattended stage would hold the right to terminate any instance in the
    // account.
    perfTest.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'TerminateOnlyOwnEphemeralInstances',
        actions: ['ec2:TerminateInstances'],
        resources: ['*'],
        conditions: {
          StringEquals: {
            'aws:RequestedRegion': cfg.region,
            'ec2:ResourceTag/ephemeral': 'true',
            'ec2:ResourceTag/Name': ['haiku-perf-gate', 'haiku-perf-gate-peer'],
          },
        },
      }),
    );
    // Stopping and starting the candidate is the stop/start regression check:
    // Haiku once came back from a stop/start reachable by ping but with nothing
    // on :22, because the page writer never flushed a short modified-page queue
    // and the sshd host key returned present-but-zeroed. Throughput is measured
    // on a machine that never went down, so only a real power cycle sees it.
    //
    // Only the candidate is ever cycled (the peer is a passive traffic partner),
    // so this stays scoped to the candidate's Name alone -- narrower than the
    // terminate grant on purpose. An unattended stage that could stop any instance
    // in the account is the hazard being avoided; a stop is less final than a
    // terminate but would still disrupt anything else running.
    perfTest.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'CycleOnlyOwnEphemeralInstances',
        actions: ['ec2:StopInstances', 'ec2:StartInstances'],
        resources: ['*'],
        conditions: {
          StringEquals: {
            'aws:RequestedRegion': cfg.region,
            'ec2:ResourceTag/ephemeral': 'true',
            'ec2:ResourceTag/Name': 'haiku-perf-gate',
          },
        },
      }),
    );
    // Drive the peer over SSM: it is the traffic peer and the driver that reaches
    // the candidate. The peer's instance id is not known at deploy time (it is
    // launched fresh each run), so SendCommand is scoped by the peer's launch tags
    // instead of a fixed instance ARN -- exactly the ephemeral+Name+Project tuple
    // the gate stamps on it, so no other instance in the account is reachable.
    //
    // Split into two statements on purpose: the AWS-RunShellScript document has no
    // resource tags, so a single statement carrying the ssm:resourceTag/* instance
    // condition would fail to authorize the document half of the call and deny
    // every SendCommand. The document grant therefore stands alone (region-scoped).
    perfTest.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'SendCommandDocument',
        actions: ['ssm:SendCommand'],
        resources: [
          `arn:aws:ssm:${cfg.region}::document/AWS-RunShellScript`,
        ],
      }),
    );
    perfTest.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'SendCommandToEphemeralPeer',
        actions: ['ssm:SendCommand'],
        resources: [
          `arn:aws:ec2:${cfg.region}:${cfg.account}:instance/*`,
        ],
        conditions: {
          StringEquals: {
            'ssm:resourceTag/Project': 'haiku-graviton',
            'ssm:resourceTag/ephemeral': 'true',
            'ssm:resourceTag/Name': 'haiku-perf-gate-peer',
          },
        },
      }),
    );
    perfTest.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'ReadSsmCommandResults',
        actions: ['ssm:GetCommandInvocation', 'ssm:ListCommandInvocations'],
        resources: ['*'],
        conditions: regionCondition,
      }),
    );

    // ---------------------------------------------------------------------
    // Native bake path (issue 1133, phase 2). Constructed ONLY with nativeBake,
    // so a stack without it synthesizes exactly the template it always did.
    // ---------------------------------------------------------------------
    const native = nativeBake ? this.nativeBakePath(cfg, workBucket, buildVpc,
      smallArmEnvironment, registerArmEnvironment, commonEnvVars, IMPORT_PREFIX) : undefined;

    // ---------------------------------------------------------------------
    // Stage 4 project: canonical promotion. The only privileged tag mutation.
    // Tightly scoped to describe/create/delete tags in the target region.
    //
    // NOT CONSTRUCTED AT ALL in the test-only "oven" variant. Deliberately a
    // missing resource rather than an unreachable one: there is then no
    // `<prefix>-promote` CodeBuild project in the account for a stray
    // `start-build`, a stale approval token or a mis-aimed agent to invoke, and
    // no role holding ec2:DeleteTags or ssm:PutParameter on the canonical
    // parameter. "The stage is never approved" is a procedure; "the project does
    // not exist" is a property of the deployed template.
    // ---------------------------------------------------------------------
    const promote = testOnly ? undefined : new codebuild.PipelineProject(this, 'Promote', {
      projectName: `${cfg.amiNamePrefix}-promote`,
      environment: smallArmEnvironment,
      timeout: cdk.Duration.minutes(15),
      environmentVariables: {
        ...commonEnvVars,
        AWS_REGION: { value: cfg.region },
        // haiku-canonical's promote runs a best-effort candidate prune after the
        // tag move (deregister-image + delete-snapshot on all but the newest N
        // candidates). This role is scoped to tag mutation ONLY -- it holds no
        // deregister/delete-snapshot rights on purpose (a promote must never be
        // able to destroy AMIs). Without this the prune logged a stream of
        // UnauthorizedOperation errors on every promote; the tag move and SSM
        // mirror both succeeded, but the noise looked like a failure. Skip the
        // prune here and run `haiku-canonical prune --apply` deliberately out of
        // band when retention actually needs enforcing.
        HG_SKIP_PRUNE: { value: '1' },
      },
      buildSpec: codebuild.BuildSpec.fromSourceFilename('graviton/pipeline/buildspecs/promote.yml'),
      logging: {
        cloudWatch: {
          logGroup: new logs.LogGroup(this, 'PromoteLogs', {
            retention: logs.RetentionDays.ONE_MONTH,
            removalPolicy: cdk.RemovalPolicy.DESTROY,
          }),
        },
      },
    });
    promote?.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'CanonicalTagManagement',
        actions: ['ec2:DescribeImages', 'ec2:CreateTags', 'ec2:DeleteTags'],
        resources: ['*'],
        conditions: regionCondition,
      }),
    );
    // haiku-canonical's promote mirrors the canonical AMI id into an SSM
    // parameter so consumers (the perf-gate peer, the ops build wave, operators)
    // can resolve it without an ec2:DescribeImages tag scan, and its check step
    // then enforces that the tag and the mirror agree. That mirror update MUST
    // move atomically with the tag or the invariant is briefly violated, so the
    // in-pipeline promote -- not a post-hoc hand correction -- owns it. Scoped to
    // exactly the one canonical-ami-id parameter (cfg.canonicalAmiParam already
    // carries its leading slash, e.g. /haiku-graviton/canonical-ami-id). This
    // grant previously lived as a hand-applied inline policy on the CDK-managed
    // role, which a future deploy would have silently wiped; owning it here makes
    // the unattended promote self-sufficient.
    promote?.addToRolePolicy(
      new iam.PolicyStatement({
        sid: 'MirrorCanonicalAmiIdToSsm',
        actions: ['ssm:PutParameter'],
        resources: [
          `arn:aws:ssm:${cfg.region}:${cfg.account}:parameter${cfg.canonicalAmiParam}`,
        ],
      }),
    );

    // ---------------------------------------------------------------------
    // The oven's disarming: an explicit DENY on every canonical-mutating action,
    // attached to every CodeBuild role in the stack.
    //
    // Absence of a Promote project is most of the guarantee, but not all of it:
    // Register and PerfTest both legitimately hold `ec2:CreateTags` on `*`
    // (Register tags the image and its snapshot; the gate tags the ephemeral
    // instances it launches). Region-scoped CreateTags on `*` includes the tag
    // KEY `canonical`, so without this the oven could set a SECOND canonical=true
    // and break the "exactly one" invariant `haiku-canonical check` enforces --
    // not by promoting, but by tagging. That is the same class of accident the
    // oven exists to rule out, so it is ruled out the same way: structurally.
    //
    // Deny, not a narrowed Allow, on purpose. An explicit Deny cannot be
    // overridden by any Allow in any other policy, so it survives a future edit
    // that widens a grant, an inline policy applied by hand, and a managed policy
    // attached later. It is also visible as its own statement in the synthesized
    // template, which is what the jest assertions read.
    //
    // ssm:PutParameter is denied outright rather than only on the canonical
    // parameter: nothing in CrossBuild/Register/Test writes any parameter, so the
    // broader deny costs nothing and cannot be sidestepped by a parameter-name
    // technicality (an alias path, a differing leading slash).
    // ---------------------------------------------------------------------
    if (testOnly) {
      const projects = [crossBuild, register, perfTest];
      if (native) projects.push(native.bake, native.parity);
      for (const project of projects) {
        project.addToRolePolicy(
          new iam.PolicyStatement({
            sid: 'DenyCanonicalTagMutation',
            effect: iam.Effect.DENY,
            actions: ['ec2:CreateTags', 'ec2:DeleteTags'],
            resources: ['*'],
            conditions: {
              // ForAnyValue: deny as soon as ONE key in the request is
              // `canonical`, whatever else is in the same call.
              'ForAnyValue:StringEquals': { 'aws:TagKeys': ['canonical'] },
            },
          }),
        );
        project.addToRolePolicy(
          new iam.PolicyStatement({
            sid: 'DenyCanonicalSsmMirror',
            effect: iam.Effect.DENY,
            actions: ['ssm:PutParameter', 'ssm:DeleteParameter'],
            resources: ['*'],
          }),
        );
      }
    }

    // ---------------------------------------------------------------------
    // Artifacts + pipeline wiring.
    // ---------------------------------------------------------------------
    const sourceArtifact = new codepipeline.Artifact('Source');
    const rawArtifact = new codepipeline.Artifact('RawImage');

    const sourceAction = new cpactions.CodeStarConnectionsSourceAction({
      actionName: 'GitHub_Source',
      owner: cfg.repoOwner,
      repo: cfg.repoName,
      branch: cfg.branch,
      connectionArn: cfg.connectionArn,
      output: sourceArtifact,
      triggerOnPush: false, // bakes are expensive; trigger manually / on demand.
      // Full clone: hand CodeBuild a real git clone instead of a zip artifact.
      // The Haiku tree relies on symlinks (e.g. src/libs/libsolv/solv/repo_haiku.h
      // -> ../ext/repo_haiku.h); the default zip artifact turns symlinks into
      // text files, which breaks the build (repo_haiku.h parsed as C). A clone
      // preserves them. Requires the build role to UseConnection (granted below).
      codeBuildCloneOutput: true,
    });

    const crossBuildAction = new cpactions.CodeBuildAction({
      actionName: 'CrossBuild_minimum_mmc',
      project: crossBuild,
      input: sourceArtifact,
      outputs: [rawArtifact],
    });

    // Native path: the bake and the parity gate, wired before Register.
    const nativeBakeAction = native && new cpactions.CodeBuildAction({
      actionName: 'NativeBake_minimum_mmc',
      project: native.bake,
      input: sourceArtifact,
      variablesNamespace: 'native',
    });
    const parityAction = nativeBakeAction && new cpactions.CodeBuildAction({
      actionName: 'Native_vs_CodeBuild_Parity',
      project: native!.parity,
      // The CodeBuild raw is the reference; the native raw is already in S3.
      input: sourceArtifact,
      extraInputs: [rawArtifact],
      environmentVariables: {
        RAW_S3_KEY: { value: nativeBakeAction.variable('RAW_S3_KEY') },
      },
      variablesNamespace: 'parity',
    });

    const registerAction = nativeBakeAction
      // Native: register the image the native bake uploaded. No RawImage input,
      // so Register never downloads the CodeBuild raw it will not use.
      ? new cpactions.CodeBuildAction({
        actionName: 'Import_and_Register',
        project: register,
        input: sourceArtifact,
        environmentVariables: {
          RAW_S3_KEY: { value: nativeBakeAction.variable('RAW_S3_KEY') },
        },
        variablesNamespace: 'reg',
      })
      : new cpactions.CodeBuildAction({
        actionName: 'Import_and_Register',
        project: register,
        // Register needs both the raw image (build output) and the scripts/tools
        // that live in the source tree (haiku-canonical, import helper).
        input: sourceArtifact,
        extraInputs: [rawArtifact],
        variablesNamespace: 'reg',
      });

    const perfTestAction = new cpactions.CodeBuildAction({
      actionName: 'Hardware_Perf_Gate',
      project: perfTest,
      input: sourceArtifact,
      environmentVariables: {
        AMI_ID: { value: registerAction.variable('AMI_ID') },
      },
    });

    const approvalAction = testOnly ? undefined : new cpactions.ManualApprovalAction({
      actionName: 'Approve_Canonical_Promotion',
      additionalInformation:
        'The Test stage already booted AMI #{reg.AMI_ID} on real Graviton hardware and ' +
        'checked that it comes up, negotiates MTU 9001, meets both throughput floors, and ' +
        'survives a stop/start with sshd answering again -- its log has the measured ' +
        'numbers and the shutdown duration. Read the log for a WARNING line: a stop that ' +
        'consumed EC2\'s full ACPI grace period means the guest never handled the power ' +
        'button, which passes on purpose but is worth knowing before you promote. ' +
        'Approve to make this the single canonical=true image, which removes canonical ' +
        'from every prior holder.',
    });

    const promoteAction = promote && new cpactions.CodeBuildAction({
      actionName: 'Promote_Canonical',
      project: promote,
      input: sourceArtifact,
      environmentVariables: {
        // Exported by the register stage's buildspec (exported-variables).
        AMI_ID: { value: registerAction.variable('AMI_ID') },
      },
    });

    // Bake stages. The oven stops at Test: the two promotion stages are absent
    // from the array, so they are absent from the deployed pipeline. Built by
    // appending rather than by filtering a six-entry list, so a stage cannot be
    // reintroduced by a predicate that silently evaluates the wrong way.
    const stages: codepipeline.StageProps[] = [{ stageName: 'Source', actions: [sourceAction] }];
    if (nativeBakeAction && parityAction) {
      // The two bakes run side by side (same runOrder); the gate needs both.
      stages.push({ stageName: 'Build', actions: [crossBuildAction, nativeBakeAction] });
      stages.push({ stageName: 'Parity', actions: [parityAction] });
    } else {
      stages.push({ stageName: 'CrossBuild', actions: [crossBuildAction] });
    }
    stages.push({ stageName: 'Register', actions: [registerAction] });
    stages.push({ stageName: 'Test', actions: [perfTestAction] });
    if (approvalAction && promoteAction) {
      stages.push({ stageName: 'Approve', actions: [approvalAction] });
      stages.push({ stageName: 'Promote', actions: [promoteAction] });
    }

    new codepipeline.Pipeline(this, 'BakePipeline', {
      pipelineName: `${cfg.amiNamePrefix}-bake`,
      pipelineType: codepipeline.PipelineType.V2,
      restartExecutionOnUpdate: false,
      // One execution per oven. Scale OUT by replicating ovens, not by running
      // one oven's pipeline against itself.
      //
      // This was PARALLEL, on the reading that "bake as many as we want" meant
      // many executions of one pipeline. It does not: the maintainer's model is
      // several oven STACKS, each taking one bake at a time. PARALLEL also had a
      // consequence nobody wanted -- two executions each launch a perf-gate
      // candidate AND an ephemeral peer, so four instances measure network
      // throughput at once. The first two oven bakes overlapped by 75s and
      // reported receive 2662 vs 4718 Mbit/s for the SAME commit (transmit
      // stable within 0.05%, floor 3000), so one was tagged perf-gate=fail. That
      // correlation is strong but it is NOT proven to be contention: the gate
      // could not be reproduced in isolation here, because its ephemeral peer
      // needs provisioning secrets only CodeBuild supplies.
      //
      // QUEUED rather than SUPERSEDED: a second request for the same oven is a
      // retry or a mistake, and SUPERSEDED would DISCARD it silently after it had
      // already spent cross-build time. Silent discard is the failure shape that
      // has already cost this project once (a stale parked approval consumed a
      // token and promoted the wrong AMI), so the oven waits instead of dropping
      // work. If a bake is wanted *now* while one is running, that is what a
      // second oven is for.
      executionMode: testOnly
        ? codepipeline.ExecutionMode.QUEUED
        : codepipeline.ExecutionMode.SUPERSEDED,
      stages,
    });

    // ---------------------------------------------------------------------
    // Outputs.
    // ---------------------------------------------------------------------
    new cdk.CfnOutput(this, 'WorkBucketName', {
      value: workBucket.bucketName,
      description:
        'S3 bucket for the raw image (import/) and cross-tools cache (cache/). ' +
        'vmimport is granted read on import/* by a bucket policy; no manual IAM step. ' +
        'Seed cache/cross-tools-arm64.tar.zst and hpkg-pool/ before the first bake.',
    });

    // Publish this WorkBucket's ARN to SSM so the ops stack's incremental-publish
    // CodeBuild can read the banked Linux host tools (cache/host-tools) from it
    // WITHOUT a fragile name-substring IAM wildcard against the CDK-auto-generated
    // bucket name. Only the TRUNK pipeline writes this well-known param: the
    // variant pipelines (HaikuGravitonBakePipeline2/3/4) each own a separate
    // auto-named bucket and would collide on the account-global param name, and
    // the ops publish only ever consumes the trunk's banked tools (its buildspec
    // hardcodes the trunk). See ops-stack.ts (bakeWorkBucketArnParam).
    if (this.stackName === 'HaikuGravitonBakePipeline') {
      new ssm.StringParameter(this, 'WorkBucketArnParam', {
        parameterName: '/debeos/bake/workbucket-arn',
        stringValue: workBucket.bucketArn,
        description: 'ARN of the trunk bake WorkBucket; consumed by DebeosOpsStack '
          + 'to grant the incremental-publish CodeBuild read on the banked host tools.',
      });
    }

    // ---------------------------------------------------------------------
    // Native path: only the parity role may ever carry the parity marker.
    // ---------------------------------------------------------------------
    // ParityDeleteOwnSnapshots (and the parity run's stale sweep) treat a
    // snapshot tagged parity-reference=true + debeos-pipeline=<prefix> as the
    // parity role's own. The parity role can set that tag only inside its own
    // StartSnapshot, but other roles here hold broad ec2:CreateTags (Register's
    // TagCandidateResources, the perf gate's LaunchEphemeralTestInstances): one
    // of them could mark ANY snapshot, and the next parity run would delete it.
    // So every other role in the stack gets an explicit Deny on writing -- or
    // stripping -- the marker key, in any call (CreateTags, or a tag-on-create
    // in RunInstances/CopySnapshot/CreateVolume, which is authorized as
    // CreateTags too). Same shape as DenyCanonicalTagMutation, but attached
    // whenever the native path exists, not only in the oven, so it comes with
    // the flag if the trunk ever turns it on.
    if (native) {
      const parityRole = native.parity.role!;
      const roles = this.node.findAll()
        .filter((c): c is iam.Role => c instanceof iam.Role && c !== parityRole);
      for (const role of roles) {
        role.addToPrincipalPolicy(new iam.PolicyStatement({
          sid: 'DenyParityMarkerTagging',
          effect: iam.Effect.DENY,
          actions: ['ec2:CreateTags', 'ec2:DeleteTags'],
          resources: ['*'],
          conditions: { 'ForAnyValue:StringEquals': { 'aws:TagKeys': [PARITY_MARKER_KEY] } },
        }));
      }
    }
  }

  /**
   * The native bake path's projects, roles, profiles and security group (issue
   * 1133, phase 2). Everything here is new and exists only when nativeBake is on.
   *
   * Two CodeBuild drivers (graviton/scripts/haiku-native-bake-driver):
   *   NativeBake  launches a builder from cfg.builderAmiParam, runs
   *               haiku-native-image-bake on it over SSM, exports RAW_S3_KEY;
   *   Parity      imports both raws as throwaway snapshots, boots one host with
   *               a volume from each and runs haiku-image-parity.
   * Two instance roles, each least-privilege for its box:
   *   NativeBuilderRole  SSM + read hpkg-pool/ + write import/haiku-ec2-native-*
   *                      + ssm-run's ssm-out/ (the box uploads its own output);
   *   NativeParityRole   SSM + ssm-out/ only -- the parity host reads its two
   *                      images off EBS, not S3.
   * They are this stack's own, scoped to THIS stack's work bucket: the ops stack's
   * BuilderRole is scoped to the trunk bake bucket only, so it cannot serve an
   * oven, whose bucket is auto-named.
   */
  private nativeBakePath(
    cfg: HaikuPipelineConfig, workBucket: s3.Bucket, buildVpc: ec2.IVpc,
    driverEnv: codebuild.BuildEnvironment, parityEnv: codebuild.BuildEnvironment,
    commonEnvVars: Record<string, codebuild.BuildEnvironmentVariable>, importPrefix: string,
  ): { bake: codebuild.PipelineProject; parity: codebuild.PipelineProject } {
    const region = cfg.region;
    const account = cfg.account;
    const regionCondition = { StringEquals: { 'aws:RequestedRegion': region } };
    const pipelineTag = cfg.amiNamePrefix;
    const NATIVE_NAME = 'haiku-native-bake';
    const PARITY_NAME = 'haiku-native-parity';
    const ssmOutArn = `arn:aws:s3:::${cfg.ssmOutBucketName}`;

    // ---- instance identities ------------------------------------------------
    const builderRole = new iam.Role(this, 'NativeBuilderRole', {
      roleName: regionalName(`${cfg.amiNamePrefix}-native-builder`, region),
      assumedBy: new iam.ServicePrincipal('ec2.amazonaws.com'),
      managedPolicies: [iam.ManagedPolicy.fromAwsManagedPolicyName('AmazonSSMManagedInstanceCore')],
    });
    // The pool the bake builds the image from: the same hpkg-pool/ prefix
    // cross-build.yml syncs, read-only, list prefix-conditioned.
    builderRole.addToPolicy(new iam.PolicyStatement({
      sid: 'ReadHpkgPool',
      actions: ['s3:GetObject'],
      resources: [workBucket.arnForObjects('hpkg-pool/*')],
    }));
    builderRole.addToPolicy(new iam.PolicyStatement({
      sid: 'ListHpkgPool',
      actions: ['s3:ListBucket'],
      resources: [workBucket.bucketArn],
      conditions: { StringLike: { 's3:prefix': ['hpkg-pool/*', 'hpkg-pool'] } },
    }));
    // The raw, into the one prefix vmimport reads. Write-only, and only the
    // native key shape the driver chooses: no read, no list, no delete.
    builderRole.addToPolicy(new iam.PolicyStatement({
      sid: 'WriteNativeRaw',
      actions: ['s3:PutObject', 's3:AbortMultipartUpload'],
      resources: [workBucket.arnForObjects(`${importPrefix}/haiku-ec2-native-*`)],
    }));
    const parityHostRole = new iam.Role(this, 'NativeParityRole', {
      roleName: regionalName(`${cfg.amiNamePrefix}-native-parity`, region),
      assumedBy: new iam.ServicePrincipal('ec2.amazonaws.com'),
      managedPolicies: [iam.ManagedPolicy.fromAwsManagedPolicyName('AmazonSSMManagedInstanceCore')],
    });
    // ssm-run's box-side wrapper uploads the command's stdout/stderr itself (the
    // DeBeOS agent never writes OutputS3, #1137) and fetches a staged script
    // when one is too large to inline.
    for (const role of [builderRole, parityHostRole]) {
      role.addToPolicy(new iam.PolicyStatement({
        sid: 'SsmRunOutput',
        actions: ['s3:PutObject', 's3:GetObject'],
        resources: [`${ssmOutArn}/ssm-out/*`],
      }));
    }
    const builderProfileName = regionalName(`${cfg.amiNamePrefix}-native-builder`, region);
    const builderProfile = new iam.CfnInstanceProfile(this, 'NativeBuilderProfile', {
      instanceProfileName: builderProfileName,
      roles: [builderRole.roleName],
    });
    const parityProfileName = regionalName(`${cfg.amiNamePrefix}-native-parity`, region);
    const parityProfile = new iam.CfnInstanceProfile(this, 'NativeParityProfile', {
      instanceProfileName: parityProfileName,
      roles: [parityHostRole.roleName],
    });

    // Egress only: both boxes are driven over SSM, fetch from GitHub/S3 through
    // the VPC's NAT and endpoints, and accept no connections at all.
    const sg = new ec2.SecurityGroup(this, 'NativeBakeSg', {
      vpc: buildVpc,
      description: 'Native bake builder + parity host: egress only, driven over SSM.',
      allowAllOutbound: true,
    });

    const driverVars: Record<string, codebuild.BuildEnvironmentVariable> = {
      ...commonEnvVars,
      AWS_REGION: { value: region },
      HG_BUILDER_AMI_PARAM: { value: cfg.builderAmiParam },
      HG_NATIVE_PROFILE: { value: builderProfileName },
      HG_PARITY_PROFILE: { value: parityProfileName },
      HG_NATIVE_SG: { value: sg.securityGroupId },
      HG_NATIVE_VPC_NAME: { value: cfg.testVpcName },
      // The fallbacks name the SAME constants loadConfig defaults from, so this
      // file cannot drift from config.ts. They used to be literals here, which
      // meant the driver's own default was dead -- this env var is always set,
      // so changing the driver alone changed nothing (PR #1249 review).
      HG_NATIVE_TYPES: { value: cfg.nativeBuilderTypes ?? NATIVE_BUILDER_TYPES },
      HG_NATIVE_DISK_GIB: { value: cfg.nativeBuilderDiskGib ?? NATIVE_BUILDER_DISK_GIB },
      HG_NATIVE_DISK_IOPS: { value: cfg.nativeBuilderDiskIops ?? NATIVE_BUILDER_DISK_IOPS },
      HG_NATIVE_DISK_MBPS: { value: cfg.nativeBuilderDiskMbps ?? NATIVE_BUILDER_DISK_MBPS },
      HG_SOURCE_REPO: { value: `https://github.com/${cfg.repoOwner}/${cfg.repoName}.git` },
      HAIKU_GRAVITON_BUCKET: { value: cfg.ssmOutBucketName },
    };
    const logGroup = (id: string) => new logs.LogGroup(this, id, {
      retention: logs.RetentionDays.ONE_MONTH,
      removalPolicy: cdk.RemovalPolicy.DESTROY,
    });

    const bake = new codebuild.PipelineProject(this, 'NativeBake', {
      projectName: `${cfg.amiNamePrefix}-native-bake`,
      environment: driverEnv,
      // Above the driver's own ceiling, so CodeBuild never kills the container
      // before its EXIT trap reaps the builder: launch + SSM wait (900 s) +
      // bootstrap (900 s) + bake budget (9000 s) + teardown (300 s) ~= 3 h 5 min.
      timeout: cdk.Duration.hours(4),
      environmentVariables: driverVars,
      buildSpec: codebuild.BuildSpec.fromSourceFilename('graviton/pipeline/buildspecs/native-bake.yml'),
      logging: { cloudWatch: { logGroup: logGroup('NativeBakeLogs') } },
    });
    const parity = new codebuild.PipelineProject(this, 'NativeParity', {
      projectName: `${cfg.amiNamePrefix}-native-parity`,
      // Uploads the 20 GiB reference raw: Register's bandwidth-sized environment.
      environment: parityEnv,
      // Above the driver's ceiling: both snapshots share ONE deadline
      // (HG_SNAPSHOT_BUDGET 3600 s) + SSM (900 s) + parity (1800 s) + teardown
      // (300 s) ~= 1 h 50 min, plus DOWNLOAD_SOURCE of the 20 GiB RawImage
      // artifact. jest re-adds the driver's own defaults against this.
      timeout: cdk.Duration.hours(3),
      environmentVariables: driverVars,
      buildSpec: codebuild.BuildSpec.fromSourceFilename('graviton/pipeline/buildspecs/native-parity.yml'),
      logging: { cloudWatch: { logGroup: logGroup('NativeParityLogs') } },
    });

    // ---- driver grants, shared shape ---------------------------------------
    const ssmOut = s3.Bucket.fromBucketName(this, 'NativeSsmOutBucket', cfg.ssmOutBucketName);
    const grantDriver = (project: codebuild.PipelineProject, name: string,
      profile: iam.CfnInstanceProfile, role: iam.Role, sid: string) => {
      project.addToRolePolicy(new iam.PolicyStatement({
        sid: `${sid}ReadBuilderAmiParam`,
        actions: ['ssm:GetParameter'],
        resources: [`arn:aws:ssm:${region}:${account}:parameter${cfg.builderAmiParam}`],
      }));
      project.addToRolePolicy(new iam.PolicyStatement({
        sid: `${sid}Describe`,
        actions: ['ec2:DescribeImages', 'ec2:DescribeInstances', 'ec2:DescribeVpcs',
          'ec2:DescribeSubnets', 'ec2:DescribeSnapshots', 'ec2:DescribeImportSnapshotTasks',
          'ssm:DescribeInstanceInformation', 'ssm:GetCommandInvocation', 'ssm:ListCommandInvocations'],
        resources: ['*'],
        conditions: regionCondition,
      }));
      // The INSTANCE half of RunInstances: only with this driver's own profile,
      // only tagged as its own box. The other resources a launch touches are in
      // the next statement (an instance-only condition would deny them).
      project.addToRolePolicy(new iam.PolicyStatement({
        sid: `${sid}LaunchOwnInstance`,
        actions: ['ec2:RunInstances'],
        resources: [`arn:aws:ec2:${region}:${account}:instance/*`],
        conditions: {
          StringEquals: {
            'ec2:InstanceProfile': profile.attrArn,
            'aws:RequestTag/Name': name,
            'aws:RequestTag/ephemeral': 'true',
            'aws:RequestTag/debeos-pipeline': pipelineTag,
          },
        },
      }));
      // The image: only an own-account AMI tagged builder-canonical=true (the
      // one promoted builder that /haiku-graviton/builder-ami-id names) -- not
      // any public or shared AMI.
      project.addToRolePolicy(new iam.PolicyStatement({
        sid: `${sid}LaunchBuilderImage`,
        actions: ['ec2:RunInstances'],
        resources: [`arn:aws:ec2:${region}::image/*`],
        conditions: {
          StringEquals: { 'ec2:Owner': account, 'ec2:ResourceTag/builder-canonical': 'true' },
        },
      }));
      project.addToRolePolicy(new iam.PolicyStatement({
        sid: `${sid}LaunchResources`,
        actions: ['ec2:RunInstances'],
        resources: [
          `arn:aws:ec2:${region}::snapshot/*`,
          `arn:aws:ec2:${region}:${account}:subnet/*`,
          `arn:aws:ec2:${region}:${account}:security-group/*`,
          `arn:aws:ec2:${region}:${account}:network-interface/*`,
          `arn:aws:ec2:${region}:${account}:volume/*`,
        ],
      }));
      // Tag-on-create only: these drivers never tag an existing resource
      // except the parity snapshots (granted to Parity alone, below).
      project.addToRolePolicy(new iam.PolicyStatement({
        sid: `${sid}TagOnLaunch`,
        actions: ['ec2:CreateTags'],
        resources: ['*'],
        conditions: { StringEquals: { 'aws:RequestedRegion': region, 'ec2:CreateAction': 'RunInstances' } },
      }));
      project.addToRolePolicy(new iam.PolicyStatement({
        sid: `${sid}TerminateOwnInstance`,
        actions: ['ec2:TerminateInstances'],
        resources: [`arn:aws:ec2:${region}:${account}:instance/*`],
        conditions: {
          StringEquals: {
            'ec2:ResourceTag/Name': name,
            'ec2:ResourceTag/ephemeral': 'true',
            'ec2:ResourceTag/debeos-pipeline': pipelineTag,
          },
        },
      }));
      project.addToRolePolicy(new iam.PolicyStatement({
        sid: `${sid}PassInstanceRole`,
        actions: ['iam:PassRole'],
        resources: [role.roleArn],
        conditions: { StringEquals: { 'iam:PassedToService': 'ec2.amazonaws.com' } },
      }));
      // SendCommand: the document alone (it has no tags), then only this
      // driver's own tagged box (same split as the perf gate's).
      project.addToRolePolicy(new iam.PolicyStatement({
        sid: `${sid}SendCommandDocument`,
        actions: ['ssm:SendCommand'],
        resources: [`arn:aws:ssm:${region}::document/AWS-RunShellScript`],
      }));
      project.addToRolePolicy(new iam.PolicyStatement({
        sid: `${sid}SendCommandToOwnBox`,
        actions: ['ssm:SendCommand'],
        resources: [`arn:aws:ec2:${region}:${account}:instance/*`],
        conditions: {
          StringEquals: {
            'ssm:resourceTag/Name': name,
            'ssm:resourceTag/ephemeral': 'true',
            'ssm:resourceTag/debeos-pipeline': pipelineTag,
          },
        },
      }));
      // ssm-run reads the box's output from ssm-out/, and stages an oversized
      // script there.
      ssmOut.grantReadWrite(project, 'ssm-out/*');
    };
    grantDriver(bake, NATIVE_NAME, builderProfile, builderRole, 'Native');
    grantDriver(parity, PARITY_NAME, parityProfile, parityHostRole, 'Parity');

    // Bake: confirm the raw landed (head-object needs s3:GetObject).
    workBucket.grantRead(bake, `${importPrefix}/haiku-ec2-native-*`);

    // Parity: read the native raw, write both raws into NEW snapshots with the
    // EBS direct APIs, delete only those snapshots. No ImportSnapshot (VM
    // Import leaves the snapshot untagged, so deleting it would need a
    // free-standing CreateTags on snapshot/* -- which can claim, then delete,
    // ANY snapshot), no vmimport PassRole, no free-standing snapshot CreateTags.
    workBucket.grantRead(parity, `${importPrefix}/haiku-ec2-native-*`);
    // ...and hash the pool hpkgs for the content check (#1254, #1291): the
    // driver reads each one by the name and ETag the bakes recorded
    // (get-object --if-match), so GetObject alone, read-only, hpkg-pool/ only.
    // Without it the first parity run after #1272 died on its first pool read.
    parity.addToRolePolicy(new iam.PolicyStatement({
      sid: 'ParityReadHpkgPool',
      actions: ['s3:GetObject'],
      resources: [workBucket.arnForObjects('hpkg-pool/*')],
    }));
    const parityTags = {
      'aws:RequestTag/parity-reference': 'true',
      'aws:RequestTag/debeos-pipeline': pipelineTag,
    };
    const parityTagKeys = ['Name', 'Project', 'ephemeral', 'parity-reference', 'debeos-pipeline', 'run-id'];
    parity.addToRolePolicy(new iam.PolicyStatement({
      sid: 'ParityStartSnapshot',
      actions: ['ebs:StartSnapshot'],
      resources: [`arn:aws:ec2:${region}::snapshot/*`],
      conditions: {
        StringEquals: parityTags,
        'ForAllValues:StringEquals': { 'aws:TagKeys': parityTagKeys },
        // A fresh disk, never an increment on (and so a read of) another snapshot.
        Null: { 'ebs:ParentSnapshot': 'true' },
      },
    }));
    // StartSnapshot's tags are authorized as ec2:CreateTags on the LITERAL
    // resource `snapshot/*` (no ec2:CreateAction is set). `${*}` is IAM's
    // literal asterisk, so this matches that one ARN and no real snapshot:
    // `create-tags --resources snap-...` is denied. Verified in us-east-2 on
    // 2026-12-12 with a scratch role holding exactly these statements.
    parity.addToRolePolicy(new iam.PolicyStatement({
      sid: 'ParityTagInStartSnapshot',
      actions: ['ec2:CreateTags'],
      resources: [`arn:aws:ec2:${region}::snapshot/\${*}`],
      conditions: {
        StringEquals: parityTags,
        'ForAllValues:StringEquals': { 'aws:TagKeys': parityTagKeys },
      },
    }));
    const ownSnapshot = {
      'aws:ResourceTag/parity-reference': 'true',
      'aws:ResourceTag/debeos-pipeline': pipelineTag,
    };
    parity.addToRolePolicy(new iam.PolicyStatement({
      sid: 'ParityWriteOwnSnapshots',
      actions: ['ebs:PutSnapshotBlock', 'ebs:CompleteSnapshot'],
      resources: [`arn:aws:ec2:${region}::snapshot/*`],
      conditions: { StringEquals: ownSnapshot },
    }));
    // Those two tags can only be on a snapshot this role started: nothing
    // grants CreateTags on an existing snapshot.
    parity.addToRolePolicy(new iam.PolicyStatement({
      sid: 'ParityDeleteOwnSnapshots',
      actions: ['ec2:DeleteSnapshot'],
      resources: [`arn:aws:ec2:${region}::snapshot/*`],
      conditions: { StringEquals: ownSnapshot },
    }));

    new cdk.CfnOutput(this, 'NativeBakeSecurityGroupId', {
      value: sg.securityGroupId,
      description: 'Egress-only SG for the native bake builder and the parity host (issue 1133).',
    });
    return { bake, parity };
  }
}
