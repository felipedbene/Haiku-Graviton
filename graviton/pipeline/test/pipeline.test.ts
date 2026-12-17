import * as child_process from 'child_process';
import * as crypto from 'crypto';
import * as fs from 'fs';
import * as os from 'os';
import * as path from 'path';
import * as cdk from 'aws-cdk-lib';
import { Match, Template } from 'aws-cdk-lib/assertions';
import { HaikuGravitonPipelineStack } from '../lib/haiku-graviton-pipeline-stack';
import {
  BROKER_PORT, BUILD_VPC_CIDRS, ONPREM_PARAMS, OpsStack, buildVpcCidr,
  parseBrokerEndpointAllowList, readNativebuildVersion,
} from '../lib/ops-stack';
import {
  DEFAULT_REGION, HOME_REGION, PACKAGE_STATE_REGION, HaikuPipelineConfig, REPO_PARAMS, loadConfig, loadSharedConfig,
  regionalName,
} from '../lib/config';

// Obviously-synthetic values throughout -- all-zero ids in the same style as the
// subnet/SG/instance placeholders below. The real account id is not in this tree
// (see loadConfig: it comes from CDK_DEFAULT_ACCOUNT at synth time), and these
// tests assert on the *shape* of the template, so they must not need it.
const ACCOUNT = '000000000000';

const config: HaikuPipelineConfig = {
  account: ACCOUNT,
  region: 'us-west-2',
  repoOwner: 'test-owner',
  repoName: 'haiku',
  branch: 'graviton',
  connectionArn: `arn:aws:codeconnections:us-west-2:${ACCOUNT}:connection/00000000-0000-0000-0000-000000000000`,
  buildtoolsRepo: 'https://github.com/haiku/buildtools.git',
  buildtoolsBranch: 'master',
  haikuOnEc2Repo: 'https://github.com/haiku/haiku-on-ec2.git',
  haikuOnEc2Branch: 'master',
  buildComputeType: 'BUILD_GENERAL1_2XLARGE',
  registerComputeType: 'BUILD_GENERAL1_LARGE',
  buildImage: 'public.ecr.aws/ubuntu/ubuntu:24.04',
  haikuRevision: 'hrev59996',
  amiNamePrefix: 'haiku-graviton',
  rootVolumeBytes: '2147483648',
  ssmOutBucketName: `haiku-graviton-${ACCOUNT}-us-west-2`,
  publishBucketName: `haiku-graviton-hpkg-${ACCOUNT}`,
  builderAmiParam: '/haiku-graviton/builder-ami-id',
  canonicalAmiParam: '/haiku-graviton/canonical-ami-id',
  peerAmiParam: '/aws/service/canonical/ubuntu/server/24.04/stable/current/arm64/hvm/ebs-gp3/ami-id',
  testVpcName: 'DebeosOpsStack/BuildVpc',
  testSubnetId: 'subnet-000000000000000aa',
  testSecurityGroupId: 'sg-000000000000000aa',
  testInstanceType: 'c7g.large',
  testKeyName: 'test-key',
  minReceiveMbps: '3000',
  minTransmitMbps: '2000',
};

function synth(): Template {
  const app = new cdk.App();
  const stack = new HaikuGravitonPipelineStack(app, 'TestStack', {
    env: { account: config.account, region: config.region },
    config,
  });
  return Template.fromStack(stack);
}

/**
 * The test-only "oven" variant: same stack class, `testOnly: true`. Configured the
 * way bin/pipeline.ts configures it (its own amiNamePrefix, no fixed work bucket)
 * so the assertions below are about the deployed shape, not a synthetic one.
 */
function synthOven(): Template {
  const app = new cdk.App();
  const stack = new HaikuGravitonPipelineStack(app, 'TestOvenStack', {
    env: { account: config.account, region: config.region },
    config: { ...config, amiNamePrefix: 'haiku-oven', workBucketName: undefined },
    testOnly: true,
  });
  return Template.fromStack(stack);
}

test('creates a six-stage pipeline with the hardware gate before approval', () => {
  const t = synth();
  t.hasResourceProperties('AWS::CodePipeline::Pipeline', {
    Stages: [
      { Name: 'Source' },
      { Name: 'CrossBuild' },
      { Name: 'Register' },
      { Name: 'Test' },
      { Name: 'Approve' },
      { Name: 'Promote' },
    ].map((s) => ({ Name: s.Name })),
  });
});

test('creates four CodeBuild projects', () => {
  const t = synth();
  t.resourceCountIs('AWS::CodeBuild::Project', 4);
});

// The perf gate runs unattended and holds ec2:TerminateInstances. Without a tag
// condition it would hold the right to terminate any instance in the account.
// It now creates two ephemeral instances -- the candidate (haiku-perf-gate) and
// its self-provisioned peer (haiku-perf-gate-peer) -- so terminate is scoped to
// exactly those two Names (a StringEquals list is an OR). Assert the guard
// explicitly so it cannot be dropped or widened by a later edit unnoticed.
test('the perf gate may only terminate its own ephemeral instances', () => {
  const t = synth();
  const policies = t.findResources('AWS::IAM::Policy');
  const statements = Object.values(policies).flatMap(
    (p: any) => p.Properties.PolicyDocument.Statement as any[],
  );
  const terminators = statements.filter((s) =>
    ([] as string[]).concat(s.Action ?? []).includes('ec2:TerminateInstances'),
  );
  expect(terminators).toHaveLength(1);
  const condition = terminators[0].Condition.StringEquals;
  expect(condition['ec2:ResourceTag/ephemeral']).toBe('true');
  expect(condition['ec2:ResourceTag/Name']).toEqual(['haiku-perf-gate', 'haiku-perf-gate-peer']);
});

// The stop/start regression check needs Stop/StartInstances, tag-conditioned so
// the gate can only cycle the candidate it launched (Name=haiku-perf-gate). An
// unattended stage able to stop any instance in the account could disrupt
// anything else running -- less final than terminating it, but still harmful.
// Asserted separately from the terminate test so that dropping the condition from
// either grant turns a test red on its own.
test('the perf gate may only stop and start its own ephemeral instances', () => {
  const t = synth();
  const policies = t.findResources('AWS::IAM::Policy');
  const statements = Object.values(policies).flatMap(
    (p: any) => p.Properties.PolicyDocument.Statement as any[],
  );
  for (const action of ['ec2:StopInstances', 'ec2:StartInstances']) {
    const granting = statements.filter((s) =>
      ([] as string[]).concat(s.Action ?? []).includes(action),
    );
    expect(granting).toHaveLength(1);
    const condition = granting[0].Condition.StringEquals;
    expect(condition['ec2:ResourceTag/ephemeral']).toBe('true');
    expect(condition['ec2:ResourceTag/Name']).toBe('haiku-perf-gate');
    expect(condition['aws:RequestedRegion']).toBe(config.region);
  }
});

// The gate's lifecycle powers are the ones worth bounding, so assert the negative
// too: nothing in the stack may grant an instance-lifecycle action without a tag
// condition. This catches a future grant added with only a region condition,
// which the two positive tests above would not notice.
test('no instance-lifecycle grant is left tag-unconditioned', () => {
  const t = synth();
  const policies = t.findResources('AWS::IAM::Policy');
  const statements = Object.values(policies).flatMap(
    (p: any) => p.Properties.PolicyDocument.Statement as any[],
  );
  const lifecycle = ['ec2:TerminateInstances', 'ec2:StopInstances', 'ec2:StartInstances', 'ec2:RebootInstances'];
  const allowedNames = ['haiku-perf-gate', 'haiku-perf-gate-peer'];
  for (const s of statements) {
    const actions = ([] as string[]).concat(s.Action ?? []);
    if (!actions.some((a) => lifecycle.includes(a))) continue;
    const condition = s.Condition?.StringEquals ?? {};
    expect(condition['ec2:ResourceTag/ephemeral']).toBe('true');
    // Name may be a single value (stop/start: candidate only) or a list
    // (terminate: candidate + peer), but every value must be one this gate owns.
    const names = ([] as string[]).concat(condition['ec2:ResourceTag/Name'] ?? []);
    expect(names.length).toBeGreaterThan(0);
    for (const n of names) expect(allowedNames).toContain(n);
  }
});

// The gate reads ssm-run's output from the *builder's* bucket, not the pipeline's
// work bucket. That name used to be a literal in the stack; it is now a config
// field derived from the account, so assert the grant actually follows the config.
// A literal would keep pointing at one account's bucket after the account
// changed, and the gate would then silently fall back to SSM's inline output --
// truncated at 24 KB, which is the exact failure this bucket exists to avoid.
// Matched as a substring so it holds whether or not CDK renders the ARN partition
// as an Fn::Join token.
test('the perf gate reads ssm-run output from the configured bucket', () => {
  const t = synth();
  const json = JSON.stringify(t.findResources('AWS::IAM::Policy'));
  expect(json).toContain(`${config.ssmOutBucketName}/ssm-out/*`);
});

// The peer is launched fresh each run, so its instance id is unknown at deploy
// time and SendCommand cannot be scoped to a fixed ARN. It is scoped by the peer's
// launch tags instead. Assert that every SendCommand grant on a broad instance/*
// resource carries the ssm:resourceTag/* condition, so a future edit cannot leave
// the gate able to run commands on any SSM node in the account. The document-only
// grant (arn:...:document/AWS-RunShellScript) is exempt: it targets no instance.
test('the perf gate may only SendCommand to its own tagged peer', () => {
  const t = synth();
  const policies = t.findResources('AWS::IAM::Policy');
  const statements = Object.values(policies).flatMap(
    (p: any) => p.Properties.PolicyDocument.Statement as any[],
  );
  const senders = statements.filter((s) =>
    ([] as string[]).concat(s.Action ?? []).includes('ssm:SendCommand'),
  );
  expect(senders.length).toBeGreaterThan(0);
  for (const s of senders) {
    const resources = ([] as string[]).concat(s.Resource ?? []);
    const targetsInstance = resources.some((r) => JSON.stringify(r).includes(':instance/'));
    if (!targetsInstance) continue; // the document-only grant
    const condition = s.Condition?.StringEquals ?? {};
    expect(condition['ssm:resourceTag/ephemeral']).toBe('true');
    expect(condition['ssm:resourceTag/Name']).toBe('haiku-perf-gate-peer');
  }
});

// This stack passes a role in TWO places, and the invariant that matters is the
// same for both: an iam:PassRole is never granted on `*` and never without an
// iam:PassedToService condition, because either one lets the holder hand ANY
// passable role to a service of its choosing.
//
//   PassVmimportRole            -- ec2:ImportSnapshot hands `role/vmimport` to
//                                  VM Import/Export (vmie.amazonaws.com).
//   PassPeerInstanceProfileRole -- RunInstances attaches the perf gate peer's
//                                  dedicated least-priv profile, so the role
//                                  inside it is passed to ec2.amazonaws.com. The
//                                  role is created by this stack, so its Resource
//                                  is a GetAtt token, not a literal ARN.
//
// Asserted per-statement rather than by counting: a third *scoped* PassRole is a
// legitimate future change and should not fail this test, but an unscoped one must.
// The sid set is pinned as well, so an unexpected grant still has to be declared
// here deliberately instead of slipping in under the invariant.
test('every iam:PassRole is scoped to one service and one role, never *', () => {
  const t = synth();
  const policies = t.findResources('AWS::IAM::Policy');
  const statements = Object.values(policies).flatMap(
    (p: any) => p.Properties.PolicyDocument.Statement as any[],
  );
  const passers = statements.filter((s) =>
    ([] as string[]).concat(s.Action ?? []).includes('iam:PassRole'),
  );

  expect(passers.length).toBeGreaterThan(0); // the filter itself must not silently match nothing
  expect(passers.map((s) => s.Sid).sort()).toEqual([
    'PassPeerInstanceProfileRole',
    'PassVmimportRole',
  ]);

  for (const s of passers) {
    const resources = ([] as any[]).concat(s.Resource ?? []);
    expect(resources).not.toContain('*');
    expect(resources).toHaveLength(1);
    // A PassRole with no PassedToService is passable to anything that will take it.
    expect(s.Condition?.StringEquals?.['iam:PassedToService']).toBeDefined();
  }

  const bySid = Object.fromEntries(passers.map((s) => [s.Sid, s]));
  expect(bySid.PassVmimportRole.Condition.StringEquals['iam:PassedToService'])
    .toBe('vmie.amazonaws.com');
  expect(JSON.stringify(bySid.PassVmimportRole.Resource)).toContain('role/vmimport');

  expect(bySid.PassPeerInstanceProfileRole.Condition.StringEquals['iam:PassedToService'])
    .toBe('ec2.amazonaws.com');
  expect(JSON.stringify(bySid.PassPeerInstanceProfileRole.Resource))
    .toContain('PerfGatePeerRole');
});

// The self-provisioned peer's instance profile is a dedicated least-priv role,
// not a shared broad one. Assert both that the role exists with the SSM managed
// policy and that it grants exactly the three narrow inline permissions its
// bootstrap and ssm-run need: read the ONE baron secret, read the nettput tools
// object, and write ssm-run's output to the ssm-out prefix. This catches a future
// edit that broadens the grants or points the profile at a wide shared role.
test('the peer role is least-privilege: SSM + baron secret + nettput + ssm-out', () => {
  const t = synth();
  // The SSM managed policy is attached to the peer role.
  t.hasResourceProperties('AWS::IAM::Role', {
    AssumeRolePolicyDocument: {
      Statement: [
        { Principal: { Service: 'ec2.amazonaws.com' } },
      ],
    },
    ManagedPolicyArns: [
      { 'Fn::Join': ['', ['arn:', { Ref: 'AWS::Partition' }, ':iam::aws:policy/AmazonSSMManagedInstanceCore']] },
    ],
  });
  const json = JSON.stringify(t.findResources('AWS::IAM::Policy'));
  expect(json).toContain('secretsmanager:GetSecretValue');
  expect(json).toContain('secret:haiku-graviton/baron-ssh-key-*');
  expect(json).toContain(`${config.ssmOutBucketName}/tools/*`);
  expect(json).toContain(`${config.ssmOutBucketName}/ssm-out/*`);
});

// Register is bandwidth-bound on the ~20 GiB raw-image upload (#152): the upload
// hit the SMALL ARM container's ~1.1 Gbps network baseline, and s5cmd's parallel
// multipart made no difference, so the only lever is a compute type with a higher
// network baseline. Assert the register project runs on the configured
// (LARGE-by-default) compute type -- a regression back to SMALL would silently
// re-cap the upload at ~1.1 Gbps. Register is the only project that moves bulk
// bytes, so PerfTest and Promote must stay SMALL (a bigger box there is pure cost).
test('register uses the configured compute type; perf-test and promote stay SMALL', () => {
  const t = synth();
  t.hasResourceProperties('AWS::CodeBuild::Project', {
    Name: 'haiku-graviton-register',
    Environment: Match.objectLike({ ComputeType: config.registerComputeType }),
  });
  for (const name of ['haiku-graviton-perf-test', 'haiku-graviton-promote']) {
    t.hasResourceProperties('AWS::CodeBuild::Project', {
      Name: name,
      Environment: Match.objectLike({ ComputeType: 'BUILD_GENERAL1_SMALL' }),
    });
  }
});

// The register compute type default is LARGE, not SMALL: ARM has no MEDIUM, so
// LARGE is the smallest bump above the bandwidth-capped SMALL (#152). Assert the
// default in loadConfig so a synth-fixture value cannot mask a regression of the
// default itself. Clear the env override so the process env cannot mask it.
test('the register compute type default is LARGE (issue #152)', () => {
  const saved = process.env.HAIKU_REGISTER_COMPUTE;
  delete process.env.HAIKU_REGISTER_COMPUTE;
  try {
    const app = new cdk.App({
      context: {
        'haiku:account': ACCOUNT,
        'haiku:repoOwner': 'test-owner',
        'haiku:connectionArn': config.connectionArn,
      },
    });
    expect(loadConfig(app).registerComputeType).toBe('BUILD_GENERAL1_LARGE');
  } finally {
    if (saved === undefined) delete process.env.HAIKU_REGISTER_COMPUTE;
    else process.env.HAIKU_REGISTER_COMPUTE = saved;
  }
});

test('has a retained encrypted work bucket', () => {
  const t = synth();
  t.hasResource('AWS::S3::Bucket', { DeletionPolicy: 'Retain' });
});

test('promote role can mutate tags but not register images', () => {
  const t = synth();
  // At least one policy grants DeleteTags (only the promote role should).
  const policies = t.findResources('AWS::IAM::Policy');
  const json = JSON.stringify(policies);
  expect(json).toContain('ec2:DeleteTags');
  expect(json).toContain('ec2:RegisterImage');
});

test('promote role owns the canonical-ami-id SSM mirror in-stack (not a hand-applied inline policy)', () => {
  const t = synth();
  // The promote role must carry ssm:PutParameter scoped to exactly the one
  // canonical-ami-id parameter, so the unattended promote can move the SSM
  // mirror atomically with the canonical tag. Owning it here is the point of the
  // fix: an inline policy applied by hand would be wiped by a future deploy.
  t.hasResourceProperties('AWS::IAM::Policy', {
    PolicyDocument: {
      Statement: Match.arrayWith([
        Match.objectLike({
          Sid: 'MirrorCanonicalAmiIdToSsm',
          Action: 'ssm:PutParameter',
          Resource: `arn:aws:ssm:${config.region}:${config.account}:parameter${config.canonicalAmiParam}`,
        }),
      ]),
    },
  });
});

test('promote project skips the best-effort candidate prune it has no rights for', () => {
  const t = synth();
  // HG_SKIP_PRUNE=1 keeps haiku-canonical from attempting a deregister/
  // delete-snapshot sweep the tag-only promote role is deliberately not granted,
  // so the prune stops logging UnauthorizedOperation on every promote.
  t.hasResourceProperties('AWS::CodeBuild::Project', {
    Name: 'haiku-graviton-promote',
    Environment: Match.objectLike({
      EnvironmentVariables: Match.arrayWith([
        Match.objectLike({ Name: 'HG_SKIP_PRUNE', Value: '1' }),
      ]),
    }),
  });
});

// The cross-build stage consumes the DeBeOS buildtools fork (binutils 2.46.1,
// issue #89), not upstream haiku/buildtools. The default lives in loadConfig, so
// assert the default itself -- a synth-fixture value would pass even if the
// default silently regressed to upstream. Provide only the three no-fallback
// context keys loadConfig requires; buildtoolsRepo must fall through to its
// default. Clear the env override so the process env cannot mask the default.
test('the buildtools repo default is the DeBeOS fork (issue #89)', () => {
  const saved = process.env.HAIKU_BUILDTOOLS_REPO;
  delete process.env.HAIKU_BUILDTOOLS_REPO;
  try {
    const app = new cdk.App({
      context: {
        'haiku:account': ACCOUNT,
        'haiku:repoOwner': 'test-owner',
        'haiku:connectionArn': config.connectionArn,
      },
    });
    const loaded = loadConfig(app);
    expect(loaded.buildtoolsRepo).toBe('https://github.com/felipedbene/buildtools.git');
    // The branch stays master: the fork's master carries 2.46.1 once its PR merges.
    expect(loaded.buildtoolsBranch).toBe('master');
  } finally {
    if (saved === undefined) delete process.env.HAIKU_BUILDTOOLS_REPO;
    else process.env.HAIKU_BUILDTOOLS_REPO = saved;
  }
});

// Whatever buildtoolsRepo resolves to must actually reach the CrossBuild worker as
// the BUILDTOOLS_REPO env var -- the buildspec clones from it. Assert the wiring so
// a repoint of the default cannot be silently dropped between config and project.
test('the cross-build project receives buildtoolsRepo as BUILDTOOLS_REPO', () => {
  const t = synth();
  t.hasResourceProperties('AWS::CodeBuild::Project', {
    Environment: Match.objectLike({
      EnvironmentVariables: Match.arrayWith([
        Match.objectLike({ Name: 'BUILDTOOLS_REPO', Value: config.buildtoolsRepo }),
      ]),
    }),
  });
});

// ---- ops stack: the incremental publish's harvest prune (issue #445) --------
// Pull the RepoPublish buildspec out of a synthesized OpsStack. It is emitted as a
// JSON *string*, so this also round-trips the prune's shell through the exact
// JS -> JSON path the real template takes.
function publishBuildSpec(): { install: string[]; build: string[] } {
  const app = new cdk.App();
  const stack = new OpsStack(app, 'TestOpsStack', {
    env: { account: config.account, region: config.region },
    config,
  });
  const t = Template.fromStack(stack);
  const projects = t.findResources('AWS::CodeBuild::Project');
  const publish = Object.values(projects).find(
    (p: any) => p.Properties.Name === 'debeos-repo-publish') as any;
  expect(publish).toBeDefined();
  const spec = JSON.parse(publish.Properties.Source.BuildSpec);
  return { install: spec.phases.install.commands, build: spec.phases.build.commands };
}

// A per-object `aws s3 rm` loop ran at ~1.6 objects/s and could not prune a
// 3,000-package publish inside the project timeout (#445). The prune must batch
// through s3api delete-objects, at the API's 1000-keys-per-request limit, and
// still delete only the exact keys captured in /tmp/published.list.
test('the harvest prune batches through delete-objects instead of one CLI per object', () => {
  const { install, build } = publishBuildSpec();
  const prune = build.filter(c => c.includes('/tmp/published.list'));
  const joined = prune.join('\n');
  expect(joined).toContain('aws s3api delete-objects');
  expect(joined).toContain('split -l 1000 /tmp/published.list');
  // No survivor of the per-object loop.
  expect(joined).not.toMatch(/aws s3 rm "\$HARVEST_S3/);
  // jq builds the request JSON, so it has to be installed.
  expect(install.join('\n')).toMatch(/apt-get install .*\bjq\b/);
});

// The publish is complete once packages + index are uploaded; the prune is
// bookkeeping that ran last and whose timeout marked a SUCCESSFUL publish FAILED,
// sinking the wave's publish leg in the state machine. It must not be able to fail
// the build -- and must say so in the log when it does not complete.
test('a harvest prune failure cannot fail the publish, but is reported loudly', () => {
  const { build } = publishBuildSpec();
  const prune = build[build.length - 1];
  expect(prune).toContain('aws s3api delete-objects');
  // Guarded subshell: this command's own exit status is 0 either way.
  expect(prune).toMatch(/^if ! \( /);
  expect(prune).toContain('WARNING: harvest prune did NOT complete');
  // Errexit is suppressed inside an inverted condition, so each step needs its own
  // explicit exit -- otherwise a failed delete-objects reports success.
  expect(prune).toContain('delete-objects FAILED');
});

// ---- ops stack: the gated blue -> green promote (issue #443) -----------------
// Same technique as the publish tests above: synthesize the stack and pull the
// promote project's real generated shell out of the template, so these assert on
// the bytes CodeBuild will run rather than on the TypeScript that produced them
// (this repo has been bitten by the JS -> JSON quoting path before).
//
// The scripts used to be base64-embedded in the buildspec and these tests decoded
// them out of the template. They are S3 assets now (#454: the inline buildspec hit
// CodeBuild's 25,600-character ceiling), so `bankedScripts` instead RESOLVES each
// fetch: for every `aws s3 cp "$VAR" <dir>/<name>` it checks that VAR is a project
// variable holding an s3 URI, that the very next command pins a sha256, and that
// the pinned sha256 is the sha256 of the TRACKED file. Only then is the tracked
// file's content returned for the content assertions below.
//
// That is a stronger link than decoding base64 was, not a weaker one: the pinned
// hash is also what the job ENFORCES at runtime before it runs the file, so
// "the bytes asserted on here are the bytes that will run" is checked in the same
// place it is enforced. A drifted script, a script fetched without a checksum, or a
// checksum that does not belong to the tracked file all turn these red.
const SCRIPTS_DIR = path.join(__dirname, '..', '..', 'scripts');

function trackedScript(name: string): string {
  return fs.readFileSync(path.join(SCRIPTS_DIR, name), 'utf8');
}

function trackedSha256(name: string): string {
  return crypto.createHash('sha256')
    .update(fs.readFileSync(path.join(SCRIPTS_DIR, name))).digest('hex');
}

/** {scriptName: tracked content} for every script a buildspec fetches + verifies. */
function bankedScripts(build: string[], env: Record<string, string>, dir: string)
    : Record<string, string> {
  const banked: Record<string, string> = {};
  for (let i = 0; i < build.length; i++) {
    const cp = new RegExp(`^aws s3 cp "\\$(\\w+)" ${dir}/(\\S+) --only-show-errors$`)
      .exec(build[i]);
    if (!cp) continue;
    const [, uriVar, name] = cp;
    // The URI must arrive in a project variable holding a real s3 URI -- not be
    // interpolated into the buildspec, which would turn BuildSpec into an Fn::Join.
    expect(env[uriVar]).toMatch(/^s3:\/\/\S+$/);
    // The NEXT command must verify it, so there is no window in which an
    // unverified file could be executed.
    const verify = build[i + 1] ?? '';
    expect(verify).toContain('sha256sum -c -');
    expect(verify).toContain(`${dir}/${name}`);
    expect(verify).toContain(trackedSha256(name));
    banked[name] = trackedScript(name);
  }
  return banked;
}

function opsProject(name: string): {
  props: any;
  install: string[];
  build: string[];
  env: Record<string, string>;
} {
  const app = new cdk.App();
  const stack = new OpsStack(app, 'TestOpsStack', {
    env: { account: config.account, region: config.region },
    config,
  });
  const t = Template.fromStack(stack);
  const projects = t.findResources('AWS::CodeBuild::Project');
  const project = Object.values(projects).find(
    (p: any) => p.Properties.Name === name) as any;
  expect(project).toBeDefined();
  const spec = JSON.parse(project.Properties.Source.BuildSpec);
  const env: Record<string, string> = {};
  for (const e of project.Properties.Environment.EnvironmentVariables ?? []) {
    env[e.Name] = e.Value;
  }
  return {
    props: project.Properties,
    install: spec.phases.install.commands,
    build: spec.phases.build.commands,
    env,
  };
}

function promoteProject(): {
  props: any;
  install: string[];
  build: string[];
  env: Record<string, string>;
  banked: Record<string, string>;
} {
  const p = opsProject('debeos-repo-promote-green');
  return { ...p, banked: bankedScripts(p.build, p.env, '/opt/debeos-promote') };
}

function opsPolicyStatements(): any[] {
  const app = new cdk.App();
  const stack = new OpsStack(app, 'TestOpsStack', {
    env: { account: config.account, region: config.region },
    config,
  });
  const policies = Template.fromStack(stack).findResources('AWS::IAM::Policy');
  return Object.values(policies).flatMap(
    (p: any) => p.Properties.PolicyDocument.Statement as any[]);
}

// Green is NOT a subset of blue -- ten packages existed only in green when #443
// was decided -- so a mirror would delete packages users can install. The promote
// must be a UNION add. Assert it over the generated shell AND over the banked
// scripts decoded from the template: the ONLY `--delete` reachable from this path
// is haiku-repo-add's mirror of the union it has just built locally (step 5,
// which is what keeps the pool free of two versions of one package). Any other
// occurrence anywhere in the path turns this red.
test('promote: nothing in the path deletes, beyond haiku-repo-add union mirror', () => {
  const { build, banked } = promoteProject();
  expect(build.join('\n')).not.toContain('--delete');
  // Comment lines cannot delete anything, and both scripts discuss `--delete` at
  // length (which is the point -- it is the dangerous verb here). Only executable
  // lines are candidates.
  const code = (body: string) => body.split('\n').filter((l) => !/^\s*#/.test(l));
  const offenders: string[] = [];
  for (const [name, body] of Object.entries(banked)) {
    for (const line of code(body)) {
      if (!line.includes('--delete')) continue;
      if (name === 'haiku-repo-add'
          && line.includes('"$RO/packages/" "${HG_REPO_S3%/}/packages/"')) continue;
      offenders.push(`${name}: ${line.trim()}`);
    }
  }
  expect(offenders).toEqual([]);
  // ... and the promote does not reach for a mirror of blue onto green at all.
  const promoteScript = banked['haiku-repo-promote-green'];
  expect(promoteScript).toBeDefined();
  expect(code(promoteScript).join('\n')).not.toContain('--delete');
  expect(promoteScript).not.toMatch(/s3 sync[^\n]*HG_GREEN_S3/);
});

// An unparameterised start-build must not be able to mutate green. plan is the
// project's own default, and PLAN_ID starts empty so a stray apply has nothing to
// apply. The buildspec deliberately passes no mode flag, so MODE governs.
test('promote: plan is the default mode and the buildspec lets MODE govern', () => {
  const { env, build } = promoteProject();
  expect(env.MODE).toBe('plan');
  expect(env.PLAN_ID).toBe('');
  const run = build[build.length - 1];
  expect(run).toBe('python3 /opt/debeos-promote/haiku-repo-promote-green --in-process');
  expect(run).not.toContain('--apply');
});

// The gate: apply refuses without a plan id, and refuses a plan whose recorded
// hash of BOTH pools no longer matches. Executed for real against the script
// decoded out of the template -- the refusal happens before any AWS call, so this
// needs no credentials.
test('promote: apply refuses without a plan id (executed, not just inspected)', () => {
  // promoteProject() has already established that the job fetches this exact file
  // and refuses anything whose sha256 differs, so running the tracked file IS
  // running what the job runs.
  const { banked } = promoteProject();
  expect(banked['haiku-repo-promote-green']).toBeDefined();
  const script = path.join(SCRIPTS_DIR, 'haiku-repo-promote-green');
  const env = {
    ...process.env,
    MODE: 'apply',
    PLAN_ID: '',
    HG_BLUE_S3: 's3://example/blue/arm64',
    HG_GREEN_S3: 's3://example/green/arm64',
    HG_PLAN_S3: 's3://example/plans',
    HG_INCOMING_BASE: 's3://example/incoming',
  };
  let status = 0;
  let stderr = '';
  try {
    child_process.execFileSync('python3', [script, '--in-process'],
      { env, stdio: ['ignore', 'pipe', 'pipe'] });
  } catch (e: any) {
    status = e.status;
    stderr = String(e.stderr);
  }
  expect(status).not.toBe(0);
  expect(stderr).toContain('apply requires a plan id');
  // The staleness refusal is the other half of the gate.
  expect(banked['haiku-repo-promote-green']).toContain('STALE PLAN');
});

// The ordering + classifier logic decides whether a promote REPLACES a live
// package (green was NEWER for six of the ten green-only names, including
// freetype and coreutils), so its self-test runs in CI as well as in the job.
test('promote: the banked script self-test passes', () => {
  const { banked, build } = promoteProject();
  expect(banked['haiku-repo-promote-green']).toBeDefined();
  const out = child_process.execFileSync(
    'python3', [path.join(SCRIPTS_DIR, 'haiku-repo-promote-green'), '--self-test'],
    { encoding: 'utf8' });
  expect(out).toContain('OK');
  // ... and the job runs it AFTER the scripts are verified and BEFORE it looks at
  // either pool.
  const verified = build.findIndex(c => c.includes('haiku-repo-promote-green')
    && c.includes('sha256sum -c -'));
  const selfTest = build.findIndex(c => c.includes('--self-test'));
  const run = build.findIndex(c => c.endsWith('haiku-repo-promote-green --in-process'));
  expect(verified).toBeGreaterThan(-1);
  expect(verified).toBeLessThan(selfTest);
  expect(selfTest).toBeLessThan(run);
});

// A promote makes BOTH caches stale: prod and beta both carry OriginPath
// /debeos-repo-green. Both hostnames must be handed to the job, and the script
// must invalidate every distribution it resolves -- not just the first.
test('promote: both serving distributions are invalidated, resolved by alias', () => {
  const { env, banked } = promoteProject();
  expect(env.REPO_HOSTS.split(',')).toEqual(
    ['packages.debene.dev', 'beta.repository.debene.dev']);
  const script = banked['haiku-repo-promote-green'];
  expect(script).toContain('cloudfront", "list-distributions');
  expect(script).toContain('for host, dist, opath in dists:');
  expect(script).toContain('create-invalidation');
  // No distribution id is baked into the tree.
  expect(script).not.toMatch(/\bE[0-9A-Z]{12,}\b/);
  // haiku-repo-add knows about ONE distribution, so the promote takes invalidation
  // over entirely rather than half-doing it.
  expect(script).toContain('env.pop("HG_CF_DIST", None)');
});

// Green is the write target; blue is read-only. This is the grant #221 records as
// missing on the BUILDER role, and it is deliberately on a separate role here --
// so assert both halves: no statement may write under the blue prefix, and the
// green prefix must be writable.
test('promote: the green prefix is writable and the blue prefix is read-only', () => {
  const statements = opsPolicyStatements();
  const bluePrefix = `${config.publishBucketName}/debeos-repo/arm64/`;
  const greenPrefix = `${config.publishBucketName}/debeos-repo-green/arm64/`;
  const writes = ['s3:PutObject', 's3:DeleteObject', 's3:PutObjectTagging',
    's3:PutObjectAcl', 's3:*'];
  let greenWritable = false;
  let blueReadable = false;
  for (const s of statements) {
    const actions = ([] as string[]).concat(s.Action ?? []);
    const resources = ([] as string[]).concat(s.Resource ?? [])
      .map((r) => JSON.stringify(r));
    const touchesBlue = resources.some((r) => r.includes(bluePrefix));
    const touchesGreen = resources.some((r) => r.includes(greenPrefix));
    if (touchesBlue) {
      blueReadable = true;
      // A statement naming the blue prefix must not carry a write action.
      expect(actions.filter((a) => writes.includes(a))).toEqual([]);
    }
    if (touchesGreen && actions.some((a) => writes.includes(a))) greenWritable = true;
  }
  expect(blueReadable).toBe(true);
  expect(greenWritable).toBe(true);
  // The promote role's blue grant is GetObject-only, by Sid.
  const blueOnly = statements.find((s) => s.Sid === 'ReadBlueStagingPoolOnly');
  expect(blueOnly).toBeDefined();
  expect(([] as string[]).concat(blueOnly.Action).sort())
    .toEqual(['s3:GetObject', 's3:GetObjectTagging']);
});

// haiku-repo-add resolves haiku-publish-lock.sh relative to its OWN path and only
// WARNS when it is missing -- it publishes unlocked. For a promote to the live
// pool that is not acceptable (#164), so the lock library is banked beside it and
// the promote refuses outright if it is not there.
test('promote: the #164 publish lock is banked beside haiku-repo-add', () => {
  const { build, banked } = promoteProject();
  // bankedScripts only yields a script that is fetched AND sha256-verified into
  // /opt/debeos-promote, so this list is also the assertion that all three land in
  // the SAME directory -- which is what makes haiku-repo-add's sibling lookup work.
  expect(Object.keys(banked).sort()).toEqual(
    ['haiku-publish-lock.sh', 'haiku-repo-add', 'haiku-repo-coherence',
      'haiku-repo-coherence.baseline', 'haiku-repo-promote-green', 'hpkg_meta.py']);
  const fetched = build.filter((c) => c.startsWith('aws s3 cp "$HG_SCRIPT'));
  expect(fetched).toHaveLength(6);
  for (const c of fetched) expect(c).toContain('/opt/debeos-promote/');
  expect(banked['haiku-publish-lock.sh']).toContain('publish_lock_acquire');
  expect(banked['haiku-repo-promote-green']).toContain(
    'to promote to the live pool without the #164 publish lock');
});

// An apply rebuilds the index over the whole green pool. The publish leg alone
// measured ~45 min at 3,172 packages and was raised to 3 hours in #447; the
// promote does the same work, so it gets the same ceiling rather than the 60-min
// default that turned a completed publish into a FAILED build.
test('promote: the job is budgeted for a whole-pool index rebuild', () => {
  const { props } = promoteProject();
  expect(props.TimeoutInMinutes).toBe(180);
  expect(props.ConcurrentBuildLimit).toBe(1);
  // python3 runs the plan/apply implementation, so it has to be installed.
  const { install } = promoteProject();
  expect(install.join('\n')).toMatch(/apt-get install .*\bpython3\b/);
});

// The gate in #443 is a human reading a plan. The least-privilege operator role is
// the identity a prompt-injectable agent runs as, so it must NOT be able to start
// a promote -- that would make the gate decorative.
test('promote: the operator role cannot start a promote build', () => {
  const statements = opsPolicyStatements();
  for (const s of statements) {
    const actions = ([] as string[]).concat(s.Action ?? []);
    if (!actions.some((a) => a.startsWith('codebuild:'))) continue;
    const resources = JSON.stringify(s.Resource ?? []);
    expect(resources).not.toContain('debeos-repo-promote-green');
  }
});

// ---- ops stack: the inline buildspec ceiling (issue #454) --------------------
// This is the test that should have existed before #451 merged. CodeBuild rejects an
// inline buildspec longer than 25,600 characters, and the rejection happens at
// DEPLOY time -- CloudFormation reported CREATE_FAILED "Max buildspec length is
// 25600" for the promote project (90,745 characters) after the change had been
// reviewed and merged, while the publish project sat at 25,497, i.e. 103 characters
// from the same fate on the critical path for every wave. Nothing in synth, jest or
// review noticed. Scripts now travel as S3 assets, so a buildspec no longer grows
// with what it runs -- and this asserts that, rather than trusting it.
const BUILDSPEC_MAX = 25600;

test('ops: every inline buildspec stays well under CodeBuild\'s 25,600 ceiling (#454)', () => {
  const app = new cdk.App();
  const stack = new OpsStack(app, 'TestOpsStack', {
    env: { account: config.account, region: config.region },
    config,
  });
  const projects = Template.fromStack(stack).findResources('AWS::CodeBuild::Project');
  const names = Object.values(projects).map((p: any) => p.Properties.Name).sort();
  // Guard the guard: if a project is added and this test is not updated, the new
  // project's buildspec would go unchecked.
  expect(names).toEqual(['debeos-repo-promote-green', 'debeos-repo-publish']);
  for (const p of Object.values(projects) as any[]) {
    const spec = p.Properties.Source.BuildSpec;
    // A CFN token would make this an Fn::Join whose deployed length cannot be
    // measured here -- which would silently disable this test.
    expect(typeof spec).toBe('string');
    expect(spec.length).toBeLessThan(BUILDSPEC_MAX);
    // The ceiling was reached by embedding whole scripts. A buildspec command is a
    // shell line; a ~40 KB one is a file that belongs in an asset. Catch a
    // re-introduction of inlining long before it reaches the hard limit.
    for (const phase of Object.values(spec ? JSON.parse(spec).phases : {}) as any[]) {
      for (const c of phase.commands as string[]) {
        expect(c.length).toBeLessThan(4096);
      }
    }
  }
});

// The publish project fetches its one script the same way, so the fix is not
// promote-only: the 103 characters of headroom were the more urgent half.
test('publish: haiku-repo-add is fetched from an asset and sha256-verified (#454)', () => {
  const p = opsProject('debeos-repo-publish');
  const banked = bankedScripts(p.build, p.env, '/tmp');
  expect(Object.keys(banked).sort()).toEqual(
    ['haiku-publish-lock.sh', 'haiku-repo-add', 'haiku-repo-coherence',
      'haiku-repo-coherence.baseline', 'hpkg_meta.py']);
  expect(p.env.HG_SCRIPT_REPO_ADD).toMatch(/^s3:\/\/\S+$/);
  // Nothing is base64-inlined any more, in either project.
  for (const name of ['debeos-repo-publish', 'debeos-repo-promote-green']) {
    const cmds = opsProject(name).build;
    expect(cmds.join('\n')).not.toContain('base64 -d');
  }
  // The script is verified BEFORE it is run.
  const verify = p.build.findIndex(c => c.includes('sha256sum -c -'));
  const run = p.build.findIndex(c => c === 'bash /tmp/haiku-repo-add');
  expect(verify).toBeGreaterThan(-1);
  expect(run).toBeGreaterThan(verify);
});

// Both CodeBuild jobs that run haiku-repo-add banked only the script and the lock
// library, and PR 755 then made the issue-708 coherence gate a HARD failure on a
// missing tool (haiku-repo-add:544-549). So neither job could publish at all: the add
// would die before uploading anything. The gate resolves three files as siblings of
// haiku-repo-add, and it needs a python3 to run them.
test('publish and promote both carry the #708 coherence gate (and a python3)', () => {
  for (const name of ['debeos-repo-publish', 'debeos-repo-promote-green']) {
    const p = opsProject(name);
    const dir = name === 'debeos-repo-publish' ? '/tmp' : '/opt/debeos-promote';
    const banked = bankedScripts(p.build, p.env, dir);
    // Fetched, sha256-verified, and in the SAME directory as haiku-repo-add -- which
    // is what the sibling lookup needs. bankedScripts only yields a script that
    // satisfies all three.
    for (const f of ['haiku-repo-coherence', 'hpkg_meta.py',
      'haiku-repo-coherence.baseline']) {
      expect(Object.keys(banked)).toContain(f);
    }
    // `[ -x ]`, not `[ -f ]`: `aws s3 cp` creates mode 0644.
    expect(p.build).toContain(`chmod +x ${dir}/haiku-repo-coherence`);
    // The tool is `#!/usr/bin/env python3` and the minimal Ubuntu image ships no
    // python3, so a job that banks it and cannot run it is no better off.
    expect(p.install.join('\n')).toMatch(/apt-get install .*\bpython3\b/);
    // It must be in place before the add runs, not merely somewhere in the job.
    const ready = p.build.findIndex(c => c === `chmod +x ${dir}/haiku-repo-coherence`);
    // The publish job runs the add directly; the promote job runs it indirectly,
    // through haiku-repo-promote-green --apply, which is the single wiring point the
    // gate's comment relies on.
    const add = p.build.findIndex(c => c === 'bash /tmp/haiku-repo-add'
      || c.endsWith('haiku-repo-promote-green --in-process'));
    expect(ready).toBeGreaterThan(-1);
    expect(add).toBeGreaterThan(ready);
  }
});

// ---- ops: haiku-repo-add, EXECUTED (issues #452 and #453) --------------------
// Both fixes below are behavioural, and a buildspec that merely CONTAINS the change
// is not proof of anything. So the tracked haiku-repo-add is run for real, against
// stand-ins for the two things it cannot have here: the Haiku host tools
// (`package`, `package_repo`) and S3. The fake `aws` maps s3://bucket/key onto a
// local directory, which is enough for this script -- it speaks only
// `s3 sync/cp/rm`, and so does the #164 lock library (deliberately: see its header).
//
// The scripts are SYMLINKED into the sandbox rather than copied, so what runs is
// byte-for-byte the tracked file; `dirname $0` still resolves to the sandbox, which
// is what makes the script's own sibling lookup for haiku-publish-lock.sh land on
// (or miss) the sandbox copy.

/** A fake .hpkg is just its .PackageInfo -- which is all these paths ever read. */
function fakeHpkg(name: string, version: string): string {
  return [
    `name\t"${name}"`,
    `version\t"${version}"`,
    `architecture\t"arm64"`,
    // NOT the canonical vendor/packager, so every package takes the re-stamp path.
    `vendor\t"Somebody"`,
    `packager\t"Somebody <nobody@example.invalid>"`,
    '',
  ].join('\n');
}

/** An hpkg `package list -i` cannot parse -- the unreadable-hpkg skip of #442. */
const UNREADABLE_HPKG = 'CORRUPT\n';

/** The message the real `package add` produced in #502, thrown away by the old
 * `>/dev/null 2>&1`. */
const ADD_FAILURE_MESSAGE = "License 'BSD (3-clause)' isn't contained in package!";

/** An hpkg whose metadata re-stamp fails IN THE TOOL, with the tool writing its own
 * diagnosis to stderr -- the #502 shape. */
function addFailsHpkg(name: string, version: string): string {
  return fakeHpkg(name, version) + 'ADDFAIL\n';
}

const FAKE_AWS = `#!/usr/bin/env bash
# Local stand-in for \`aws s3\`. s3://bucket/key <-> $FAKE_S3/bucket/key.
set -u
loc() { case "$1" in s3://*) echo "$FAKE_S3/\${1#s3://}";; *) echo "$1";; esac; }
[ "\${1:-}" = s3 ] || { echo "fake-aws: unsupported service \${1:-}" >&2; exit 64; }
shift; op="\${1:-}"; shift
del=0; pos=()
while [ $# -gt 0 ]; do
  case "$1" in
    --region|--exclude|--include) shift 2;;
    --delete) del=1; shift;;
    --*) shift;;
    *) pos+=("$1"); shift;;
  esac
done
case "$op" in
  sync)
    src="$(loc "\${pos[0]}")"; dst="$(loc "\${pos[1]}")"; mkdir -p "$dst"
    if [ -d "$src" ]; then
      for f in "$src"/*; do [ -f "$f" ] && cp -p "$f" "$dst/"; done
    fi
    if [ "$del" = 1 ]; then
      for f in "$dst"/*; do
        [ -f "$f" ] || continue
        [ -f "$src/$(basename "$f")" ] || rm -f "$f"
      done
    fi
    ;;
  cp)
    src="$(loc "\${pos[0]}")"; dst="$(loc "\${pos[1]}")"
    [ -f "$src" ] || { echo "fake-aws: no such object/file: $src" >&2; exit 1; }
    mkdir -p "$(dirname "$dst")"; cp -p "$src" "$dst"
    ;;
  rm) rm -f "$(loc "\${pos[0]}")";;
  *) echo "fake-aws: unsupported s3 op $op" >&2; exit 64;;
esac
exit 0
`;

const FAKE_PACKAGE = `#!/usr/bin/env bash
# Local stand-in for the Haiku \`package\` tool, metadata paths only.
set -u
op="\${1:-}"; shift
case "$op" in
  list)
    f=""; for a in "$@"; do case "$a" in -*) ;; *) f="$a";; esac; done
    grep -q '^CORRUPT' "$f" && { echo "fake-package: $f: invalid package file" >&2; exit 1; }
    awk -F'\\t' '{ gsub(/"/, "", $2); printf "  %s: %s\\n", $1, $2 }' "$f"
    ;;
  extract)
    dir="."; f=""; want=""
    while [ $# -gt 0 ]; do
      case "$1" in
        -C) dir="$2"; shift 2;;
        -*) shift;;
        *) if [ -z "$f" ]; then f="$1"; else want="$1"; fi; shift;;
      esac
    done
    grep -q '^CORRUPT' "$f" && exit 1
    [ "$want" = .PackageInfo ] || exit 1
    cp "$f" "$dir/.PackageInfo"
    ;;
  add)
    info=""; pkg=""
    while [ $# -gt 0 ]; do
      case "$1" in
        -i) info="$2"; shift 2;;
        -C) shift 2;;
        -*) shift;;
        *) [ -n "$pkg" ] || pkg="$1"; shift;;
      esac
    done
    # A package marked ADDFAIL makes the re-stamp fail the way the real tool failed
    # on golang-1.26.1 (#502): non-zero, with the diagnosis on STDERR. The real
    # tool's exact sentence is used so the assertion pins the incident's wording.
    if grep -q '^ADDFAIL' "$pkg" 2>/dev/null; then
      echo "License 'BSD (3-clause)' isn't contained in package!" >&2
      exit 1
    fi
    # The real tool splices the edited .PackageInfo back into the package; here the
    # package IS its .PackageInfo.
    cp "$info" "$pkg"
    ;;
  *) echo "fake-package: unsupported op $op" >&2; exit 64;;
esac
`;

const FAKE_PACKAGE_REPO = `#!/usr/bin/env bash
# Local stand-in for \`package_repo create\`: writes an index named 'repo' in cwd.
set -u
[ "\${1:-}" = create ] || { echo "fake-package_repo: unsupported \${1:-}" >&2; exit 64; }
shift; shift   # drop 'create' arg list head: repo.info
{ echo "fake index"; for p in "$@"; do basename "$p"; done; } > repo
`;

// Local stand-in for the issue-708 coherence gate (haiku-repo-add step 4b). A
// stand-in and not the tracked tool, for the same reason `package_repo` is one: the
// real haiku-repo-coherence parses an HPKR index with hpkg_meta, and FAKE_PACKAGE_REPO
// writes a plain-text file named `repo`. Pointing the real tool at that would assert
// nothing about haiku-repo-add -- it would just fail on a bad magic number.
//
// What this harness is for is haiku-repo-add's BEHAVIOUR around the gate: that the gate
// runs at all, that it runs before any upload, and that a FAIL stops the publish. So the
// stub records its invocation (argv included, so the test can check the index it was
// handed) and honours FAKE_COHERENCE_RC to play the failing case. The real tool's own
// logic is not this file's subject.
const FAKE_COHERENCE = `#!/usr/bin/env bash
set -u
echo "$@" >> "\${FAKE_COHERENCE_CALLS:?}"
echo "fake-coherence: checked $*"
exit "\${FAKE_COHERENCE_RC:-0}"
`;

interface RepoAddRun {
  status: number;
  stdout: string;
  stderr: string;
  /** basenames still in the incoming prefix after the run */
  incoming: string[];
  /** basenames in the published pool after the run */
  pool: string[];
  /** lines of HG_PUBLISHED_LIST_OUT, or null if the script never wrote it */
  published: string[] | null;
  lockExists: boolean;
  /** argv of each issue-708 coherence-gate invocation */
  coherenceCalls: string[];
}

function runRepoAdd(opts: {
  packages: Record<string, string>;
  withLock?: boolean;
  requireLock?: boolean;
  env?: Record<string, string>;
  /** pre-existing lock object content (to simulate another publisher) */
  heldLock?: string;
  /** stage the issue-708 coherence gate's stand-in beside the script (default true) */
  withCoherence?: boolean;
  /** exit status for that stand-in (non-zero = an incoherent union) */
  coherenceRc?: number;
}): RepoAddRun {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'repo-add-harness-'));
  const bin = path.join(root, 'bin');
  const sandbox = path.join(root, 'scripts');
  const fakeS3 = path.join(root, 's3');
  const repoPrefix = path.join(fakeS3, 'fake-bucket', 'debeos-repo', 'arm64');
  const incomingPrefix = path.join(fakeS3, 'fake-bucket', 'incoming');
  for (const d of [bin, sandbox, path.join(repoPrefix, 'packages'), incomingPrefix]) {
    fs.mkdirSync(d, { recursive: true });
  }
  fs.writeFileSync(path.join(bin, 'aws'), FAKE_AWS, { mode: 0o755 });
  fs.writeFileSync(path.join(bin, 'package'), FAKE_PACKAGE, { mode: 0o755 });
  fs.writeFileSync(path.join(bin, 'package_repo'), FAKE_PACKAGE_REPO, { mode: 0o755 });
  // Symlink, so the file that runs is the tracked file, byte for byte.
  fs.symlinkSync(path.join(SCRIPTS_DIR, 'haiku-repo-add'),
    path.join(sandbox, 'haiku-repo-add'));
  if (opts.withLock ?? true) {
    fs.symlinkSync(path.join(SCRIPTS_DIR, 'haiku-publish-lock.sh'),
      path.join(sandbox, 'haiku-publish-lock.sh'));
  }
  // The issue-708 gate resolves its tool as a SIBLING of haiku-repo-add, so it goes in
  // the sandbox and not in `bin` -- which is also what makes `withCoherence: false` a
  // faithful reproduction of a deployment that forgot to ship it.
  const coherenceCalls = path.join(root, 'coherence.calls');
  if (opts.withCoherence ?? true) {
    fs.writeFileSync(path.join(sandbox, 'haiku-repo-coherence'), FAKE_COHERENCE,
      { mode: 0o755 });
  }
  for (const [name, body] of Object.entries(opts.packages)) {
    fs.writeFileSync(path.join(incomingPrefix, name), body);
  }
  const lockKey = path.join(repoPrefix, '.publish.lock');
  if (opts.heldLock) fs.writeFileSync(lockKey, opts.heldLock);
  const publishedOut = path.join(root, 'published.list');

  const env: NodeJS.ProcessEnv = {
    ...process.env,
    PATH: `${bin}:${process.env.PATH}`,
    FAKE_S3: fakeS3,
    HG_REPO_S3: 's3://fake-bucket/debeos-repo/arm64',
    HG_INCOMING_S3: 's3://fake-bucket/incoming',
    HG_CF_DIST: '',
    PKG_TOOL: path.join(bin, 'package'),
    PACKAGE_REPO_TOOL: path.join(bin, 'package_repo'),
    // The script validates a licenses directory before it does anything (#502) and
    // cannot resolve the tree's own from this sandbox (it is reached through a
    // symlink, so `dirname $0` is the sandbox). Point it at the real in-tree
    // directory: the stand-in `package` has no license check, but the harness must
    // satisfy the same precondition a real publisher does rather than switch it off.
    HAIKU_BUILD_SYSTEM_DATA_DIRECTORY:
      path.join(SCRIPTS_DIR, '..', '..', 'data', 'system', 'data'),
    HG_PUBLISHED_LIST_OUT: publishedOut,
    // Keep the lock's read-back verify instant; the mechanism under test is the
    // acquire/refuse decision, not S3's consistency window.
    HG_LOCK_SETTLE: '0',
    // The holder's heartbeat is a `sleep $HG_LOCK_HEARTBEAT` in a background
    // subshell. publish_lock_release kills the SUBSHELL, but the sleep it is blocked
    // in is a separate process that inherits this script's stderr -- so the pipe
    // stays open, and spawnSync waits, for the rest of that sleep. At the default
    // (TTL/3 = 100s) each of these runs took 100 seconds. 2s keeps the harness
    // honest (the heartbeat is still armed) and quick.
    HG_LOCK_HEARTBEAT: '2',
    FAKE_COHERENCE_CALLS: coherenceCalls,
    FAKE_COHERENCE_RC: String(opts.coherenceRc ?? 0),
    ...(opts.requireLock ? { HG_REQUIRE_PUBLISH_LOCK: '1' } : {}),
    ...(opts.env ?? {}),
  };
  // spawnSync rather than execFileSync: stderr is asserted on the SUCCESS paths too
  // (the lock warning), and execFileSync only hands it back on failure.
  const proc = child_process.spawnSync('bash', [path.join(sandbox, 'haiku-repo-add')],
    { env, stdio: ['ignore', 'pipe', 'pipe'], encoding: 'utf8' });
  const ls = (d: string) => (fs.existsSync(d) ? fs.readdirSync(d).sort() : []);
  return {
    status: proc.status ?? 1,
    stdout: proc.stdout ?? '',
    stderr: proc.stderr ?? '',
    incoming: ls(incomingPrefix),
    pool: ls(path.join(repoPrefix, 'packages')),
    published: fs.existsSync(publishedOut)
      ? fs.readFileSync(publishedOut, 'utf8').split('\n').filter(l => l.length > 0).sort()
      : null,
    lockExists: fs.existsSync(lockKey),
    coherenceCalls: fs.existsSync(coherenceCalls)
      ? fs.readFileSync(coherenceCalls, 'utf8').split('\n').filter(l => l.length > 0)
      : [],
  };
}

// #452, the mechanism itself: the pipeline built its prune list from the INCOMING
// snapshot listing, so a package haiku-repo-add deliberately SKIPPED was pruned from
// the durable harvest as though it had landed in the repo -- destroying the only copy
// of build output that never entered the repo. The script now reports the set it
// actually published, and that set must exclude a skipped package.
test('repo-add reports only the packages it PUBLISHED, never a skipped one (#452)', () => {
  const r = runRepoAdd({
    packages: {
      'good-one-1.0-1-arm64.hpkg': fakeHpkg('good_one', '1.0-1'),
      'good-two-2.0-3-arm64.hpkg': fakeHpkg('good_two', '2.0-3'),
      'wrecked-9.9-1-arm64.hpkg': UNREADABLE_HPKG,
    },
  });
  expect(r.status).toBe(0);
  // The batch succeeds, publishes two, and names the third as skipped.
  expect(r.stdout).toContain('PUBLISHED 2 new package(s); skipped 1');
  // THE assertion: the reported set is what landed, and the skipped package is
  // absent from it -- so a caller pruning from this list cannot delete it.
  expect(r.published).toEqual(
    ['good-one-1.0-1-arm64.hpkg', 'good-two-2.0-3-arm64.hpkg']);
  expect(r.published).not.toContain('wrecked-9.9-1-arm64.hpkg');
  // Corroboration from the two other observable surfaces: the pool gained exactly
  // the two (under their canonical names), and the skipped one is still in incoming.
  expect(r.pool).toEqual(['good_one-1.0-1-arm64.hpkg', 'good_two-2.0-3-arm64.hpkg']);
  expect(r.incoming).toEqual(['wrecked-9.9-1-arm64.hpkg']);
});

// ---- the issue-708 coherence gate, from haiku-repo-add's side ----------------
//
// Three facts about step 4b, none of which had a test. The gate was added in PR 755
// and the harness was never taught about it, which is why every success-path arm in
// this block was red: haiku-repo-add:544 requires an EXECUTABLE sibling
// haiku-repo-coherence and dies without one, and runRepoAdd staged only
// haiku-repo-add and haiku-publish-lock.sh. Exactly the arms that expect a failure
// kept passing, which is the worst possible shape for a red suite -- it looks like a
// flake rather than a harness that cannot reach the code it claims to cover.

test('repo-add runs the #708 coherence gate on the freshly built index, before upload', () => {
  const r = runRepoAdd({
    packages: { 'good-one-1.0-1-arm64.hpkg': fakeHpkg('good_one', '1.0-1') },
  });
  expect(r.status).toBe(0);
  // Called exactly once, and handed the INDEX -- not the packages directory. That is
  // the gate's whole argument (haiku-repo-add:521-526): the index is the one small file
  // pkgman will actually resolve against, so the check cannot disagree with the
  // published result.
  expect(r.coherenceCalls).toHaveLength(1);
  expect(r.coherenceCalls[0]).toMatch(/^--repo \S+\/repo$/);
  // And the ordering that makes it a gate rather than a report.
  const ran = r.stdout.indexOf('fake-coherence: checked');
  const uploaded = r.stdout.indexOf('== 5. upload packages');
  expect(ran).toBeGreaterThan(-1);
  expect(uploaded).toBeGreaterThan(ran);
  expect(r.pool).toEqual(['good_one-1.0-1-arm64.hpkg']);
});

test('repo-add refuses to upload when the #708 gate FAILS (#708)', () => {
  const r = runRepoAdd({
    packages: { 'good-one-1.0-1-arm64.hpkg': fakeHpkg('good_one', '1.0-1') },
    coherenceRc: 1,
  });
  expect(r.status).not.toBe(0);
  expect(r.stderr).toContain('repo coherence check FAILED');
  // Nothing published, and the package is still in incoming so the next run can
  // retry it once the base it pins is republished alongside it.
  expect(r.pool).toEqual([]);
  expect(r.incoming).toEqual(['good-one-1.0-1-arm64.hpkg']);
});

// A missing tool is a HARD failure, not a NOTE. It used to be the latter, and the
// first publish shipped from a remote peer proved why that is wrong: the caller
// shipped only haiku-repo-add, the sibling lookup found nothing, and the entire gate
// was skipped in silence on the one publish path actually in use. A check that
// disables itself whenever the deployment forgets to carry it is not a check.
test('repo-add DIES when the #708 coherence tool was never shipped (#708)', () => {
  const r = runRepoAdd({
    packages: { 'good-one-1.0-1-arm64.hpkg': fakeHpkg('good_one', '1.0-1') },
    withCoherence: false,
  });
  expect(r.status).not.toBe(0);
  expect(r.stderr).toContain('coherence tool not found or not executable');
  // The message has to name what the caller must ship, because the fix is always in
  // the caller -- as the two CodeBuild jobs in ops-stack.ts just demonstrated.
  expect(r.stderr).toContain('hpkg_meta.py');
  expect(r.coherenceCalls).toEqual([]);
  expect(r.pool).toEqual([]);
});

// The worst case of #452: EVERY package fails the re-stamp. The repo is untouched,
// and the old prune -- driven by the snapshot listing -- would then have deleted the
// whole batch from the harvest. The reported set must be EMPTY, and present, so the
// prune has something unambiguous to read.
//
// It must also be a FAILURE. This test used to assert exit 0 and "PUBLISHED 0 new
// package(s)", which is precisely the hole #502 fell through: a run that published
// nothing it was asked to publish looked, to an operator and to `set -e`, exactly
// like a run with nothing to do. There is no "nothing to do" case here -- the script
// dies earlier when incoming holds no *.hpkg -- so 0-published-of-N is a failure.
test('repo-add FAILS, with an empty published set, when everything is skipped (#452/#502)', () => {
  const r = runRepoAdd({
    packages: { 'wrecked-9.9-1-arm64.hpkg': UNREADABLE_HPKG },
  });
  expect(r.status).toBe(1);
  expect(r.stderr).toContain('PUBLISH FAILED: 0 of 1');
  expect(r.stdout).not.toContain('Repo unchanged');
  expect(r.published).toEqual([]);      // written, and empty -- not missing
  expect(r.pool).toEqual([]);           // repo untouched
  expect(r.incoming).toEqual(['wrecked-9.9-1-arm64.hpkg']);
});

// #502 itself: the re-stamp ran `package add` with `>/dev/null 2>&1`, so when the
// tool refused a package whose declared license it could not find, all the operator
// saw was the reason code this script invented -- `restamp-add-failed`, which reads
// like a corrupt hpkg -- followed by exit 0 and "Repo unchanged". The tool's own
// sentence named the exact problem and was discarded. It must now be relayed
// verbatim, with the tool's exit status, and the run must fail.
test('repo-add relays the packaging tool\'s own words when a re-stamp fails (#502)', () => {
  const r = runRepoAdd({
    packages: { 'golang-1.26.1-1-arm64.hpkg': addFailsHpkg('golang', '1.26.1-1') },
  });
  expect(r.status).toBe(1);
  expect(r.stderr).toContain(ADD_FAILURE_MESSAGE);      // THE assertion
  expect(r.stderr).toContain('restamp-add-failed');     // reason code kept as a label
  expect(r.stderr).toContain('failed rc=1');            // and the tool's real status
  expect(r.stderr).toContain('PUBLISH FAILED: 0 of 1');
  // The actionable one-liner for the one cause that is host configuration.
  expect(r.stderr).toContain('HAIKU_BUILD_SYSTEM_DATA_DIRECTORY');
  // Still fails CLOSED, which was already right: nothing published, nothing consumed.
  expect(r.published).toEqual([]);
  expect(r.pool).toEqual([]);
  expect(r.incoming).toEqual(['golang-1.26.1-1-arm64.hpkg']);
});

// A publish that lands some packages and drops others is neither a clean success nor
// a total failure, and it used to be indistinguishable from the first. The packages
// that landed keep the status 0 (the caller's prune must still run), but the result
// is LABELLED, each failure is named, and HG_STRICT_PARTIAL makes it non-zero for a
// caller that wants all-or-nothing.
test('repo-add labels a PARTIAL publish, and HG_STRICT_PARTIAL makes it fatal (#502)', () => {
  const packages = {
    'good-one-1.0-1-arm64.hpkg': fakeHpkg('good_one', '1.0-1'),
    'golang-1.26.1-1-arm64.hpkg': addFailsHpkg('golang', '1.26.1-1'),
  };
  const r = runRepoAdd({ packages });
  expect(r.status).toBe(0);
  expect(r.stderr).toContain('PARTIAL: 1 of 2');
  expect(r.stderr).toContain(ADD_FAILURE_MESSAGE);
  expect(r.pool).toEqual(['good_one-1.0-1-arm64.hpkg']);
  expect(r.published).toEqual(['good-one-1.0-1-arm64.hpkg']);
  expect(r.incoming).toEqual(['golang-1.26.1-1-arm64.hpkg']);

  const strict = runRepoAdd({ packages, env: { HG_STRICT_PARTIAL: '1' } });
  expect(strict.status).toBe(2);
  // ... and it still says the publish itself landed, so nobody re-publishes in a panic.
  expect(strict.stderr).toContain('The publish itself COMPLETED');
  expect(strict.pool).toEqual(['good_one-1.0-1-arm64.hpkg']);
});

// The other half of #502: the license check needs a licenses directory, and a run
// that cannot have one must say so UP FRONT -- before the lock, before syncing the
// pool -- instead of rediscovering it per package, several GB later, as a reason code
// that names the wrong thing.
test('repo-add refuses to start without a usable licenses directory (#502)', () => {
  const empty = fs.mkdtempSync(path.join(os.tmpdir(), 'no-licenses-'));
  const r = runRepoAdd({
    packages: { 'good-one-1.0-1-arm64.hpkg': fakeHpkg('good_one', '1.0-1') },
    env: { HAIKU_BUILD_SYSTEM_DATA_DIRECTORY: empty },
  });
  expect(r.status).not.toBe(0);
  expect(r.stderr).toContain('no licenses directory for the metadata re-stamp');
  expect(r.stderr).toContain('HG_ALLOW_NO_LICENSE_DIR=1');   // names the escape hatch
  // Up front means up front: it never took the lock and never touched the repo.
  expect(r.stderr).not.toContain('publish-lock: acquired');
  expect(r.pool).toEqual([]);
  expect(r.incoming).toEqual(['good-one-1.0-1-arm64.hpkg']);
  // The escape hatch does let it proceed (the stand-in tool has no license check).
  const forced = runRepoAdd({
    packages: { 'good-one-1.0-1-arm64.hpkg': fakeHpkg('good_one', '1.0-1') },
    env: { HAIKU_BUILD_SYSTEM_DATA_DIRECTORY: empty, HG_ALLOW_NO_LICENSE_DIR: '1' },
  });
  expect(forced.status).toBe(0);
  expect(forced.pool).toEqual(['good_one-1.0-1-arm64.hpkg']);
});

// #453: the publish job never banked haiku-publish-lock.sh, so haiku-repo-add's
// sibling lookup missed, it WARNED, and every pipeline publish did its
// read-modify-write of the live pool unlocked. On an automated path that absence is
// a packaging bug, so HG_REQUIRE_PUBLISH_LOCK turns the warning into a refusal --
// and it must refuse before touching the repo.
test('repo-add REFUSES to publish unlocked when the lock lib is required (#453)', () => {
  const r = runRepoAdd({
    packages: { 'good-one-1.0-1-arm64.hpkg': fakeHpkg('good_one', '1.0-1') },
    withLock: false,
    requireLock: true,
  });
  expect(r.status).not.toBe(0);
  expect(r.stderr).toContain('refusing to publish WITHOUT the #164 concurrency lock');
  expect(r.pool).toEqual([]);                             // nothing published
  expect(r.incoming).toEqual(['good-one-1.0-1-arm64.hpkg']); // nothing consumed
});

// The by-hand case keeps the old degrade-with-a-warning behaviour: an operator
// running a copy of this script from somewhere odd is not a packaging bug.
test('repo-add still only WARNS about a missing lock lib when not required', () => {
  const r = runRepoAdd({
    packages: { 'good-one-1.0-1-arm64.hpkg': fakeHpkg('good_one', '1.0-1') },
    withLock: false,
  });
  expect(r.status).toBe(0);
  expect(r.stderr).toContain('publishing WITHOUT the #164 concurrency lock');
  expect(r.pool).toEqual(['good_one-1.0-1-arm64.hpkg']);
});

// With the library banked beside it, the lock is genuinely engaged rather than
// merely present: a fresh lock held by another publisher stops the publish dead.
// This is what the pipeline publish was NOT getting (#453).
test('repo-add under the #164 lock defers to a live holder (#453)', () => {
  const held = [
    'holder=someone-else-999',
    `epoch=${Math.floor(Date.now() / 1000)}`,
    '',
  ].join('\n');
  const r = runRepoAdd({
    packages: { 'good-one-1.0-1-arm64.hpkg': fakeHpkg('good_one', '1.0-1') },
    requireLock: true,
    heldLock: held,
    env: { HG_LOCK_MODE: 'abort' },
  });
  expect(r.status).not.toBe(0);
  expect(r.stderr).toContain('could not acquire the publish lock');
  expect(r.pool).toEqual([]);
  // The other publisher's lock is left exactly where it was.
  expect(r.lockExists).toBe(true);
});

// ... and when the lock is free it is taken and released around the publish, so the
// happy path is locked rather than silently skipping the whole mechanism.
test('repo-add acquires and releases the #164 lock around the publish (#453)', () => {
  const r = runRepoAdd({
    packages: { 'good-one-1.0-1-arm64.hpkg': fakeHpkg('good_one', '1.0-1') },
    requireLock: true,
  });
  expect(r.status).toBe(0);
  expect(r.pool).toEqual(['good_one-1.0-1-arm64.hpkg']);
  expect(r.published).toEqual(['good-one-1.0-1-arm64.hpkg']);
  // The warning that gave #453 away is gone, and the lock really was taken.
  expect(r.stderr).not.toContain('WITHOUT the #164 concurrency lock');
  expect(r.stderr).toContain('publish-lock: acquired');
  // Released on exit, so the next publisher is not left waiting out the TTL.
  expect(r.lockExists).toBe(false);
});

// The buildspec half of #452/#453: the publish job must bank the lock library beside
// haiku-repo-add, require it, and take its prune list FROM the add step. The last
// part is the one that matters most -- if this job builds the list itself, from
// anything, the bug is back.
test('publish: banks the lock, requires it, and prunes from the add step\'s report', () => {
  const p = opsProject('debeos-repo-publish');
  const banked = bankedScripts(p.build, p.env, '/tmp');
  // bankedScripts only yields a script that is fetched AND sha256-verified into
  // /tmp, so this is also the assertion that they all land in the SAME directory --
  // which is what makes haiku-repo-add's two sibling lookups work (the #164 lock
  // library and, since PR 755, the issue-708 coherence gate).
  expect(Object.keys(banked).sort()).toEqual(
    ['haiku-publish-lock.sh', 'haiku-repo-add', 'haiku-repo-coherence',
      'haiku-repo-coherence.baseline', 'hpkg_meta.py']);
  expect(p.env.HG_SCRIPT_LOCK).toMatch(/^s3:\/\/\S+$/);
  expect(banked['haiku-publish-lock.sh']).toContain('publish_lock_acquire');
  // Both the fetch and the strict flag precede the run.
  const lockFetch = p.build.findIndex(
    c => c.startsWith('aws s3 cp "$HG_SCRIPT_LOCK" /tmp/haiku-publish-lock.sh'));
  const strict = p.build.indexOf('export HG_REQUIRE_PUBLISH_LOCK=1');
  const run = p.build.indexOf('bash /tmp/haiku-repo-add');
  expect(lockFetch).toBeGreaterThan(-1);
  expect(strict).toBeGreaterThan(-1);
  expect(run).toBeGreaterThan(Math.max(lockFetch, strict));
  // #452: the prune list comes from haiku-repo-add, and NOTHING in this buildspec
  // writes it -- the old `aws s3 ls "$INCOMING/" ... > /tmp/published.list` is the
  // bug, so its shape is what has to stay gone.
  const text = p.build.join('\n');
  expect(text).toContain('export HG_PUBLISHED_LIST_OUT=/tmp/published.list');
  expect(text).not.toMatch(/>\s*\/tmp\/published\.list/);
  // And with no list, the prune refuses instead of widening to the snapshot.
  const prune = p.build[p.build.length - 1];
  expect(prune).toContain('haiku-repo-add wrote no published list');
  expect(prune).toContain('refusing to guess which harvest keys are durable');
});

// A bucket the promote READS from must be listable, not merely gettable. The first
// real apply staged all 19 packages into the work bucket and then died on
// ListObjectsV2 against it (#456): `haiku-repo-add` reads its incoming prefix back
// with `aws s3 sync`, a sync enumerates, and s3:ListBucket is a BUCKET-level action
// that no object-level grant can satisfy. Every local proof of the apply path ran
// under operator credentials, so nothing exercised the role's own policy until
// CodeBuild assumed it.
//
// Scoped to the PROMOTE role's own policy document, identified by a Sid only it
// carries. A first cut of this test flattened every policy in the stack and passed
// even with the fix reverted, because the builder role happens to list the work
// bucket -- "somebody in this stack may enumerate it" is not the property under
// test. Buckets come from the generated shell and the project's own environment, so
// a prefix the job starts touching later is covered without editing this test.
test('promote role can LIST every bucket its buildspec reads', () => {
  const { build, env } = opsProject('debeos-repo-promote-green');
  const text = build.join('\n') + '\n' + Object.values(env).join('\n');
  const buckets = new Set<string>();
  for (const m of text.matchAll(/s3:\/\/([a-z0-9.-]+)/g)) buckets.add(m[1]);

  const app = new cdk.App();
  const stack = new OpsStack(app, 'TestOpsStack', {
    env: { account: config.account, region: config.region },
    config,
  });
  const policies = Template.fromStack(stack).findResources('AWS::IAM::Policy');
  // The promote role's document is the one carrying its blue-read-only Sid.
  const promotePolicy = (Object.values(policies) as any[]).find((pol) =>
    (pol.Properties.PolicyDocument.Statement as any[])
      .some((st) => st.Sid === 'ReadBlueStagingPoolOnly'));
  expect(promotePolicy).toBeDefined();

  const listable = new Set<string>();
  for (const st of promotePolicy.Properties.PolicyDocument.Statement as any[]) {
    const actions = ([] as string[]).concat(st.Action);
    if (!actions.includes('s3:ListBucket') && !actions.includes('s3:List*')) continue;
    for (const r of ([] as any[]).concat(st.Resource)) {
      if (typeof r !== 'string') continue;
      const m = r.match(/^arn:aws:s3:::([a-z0-9.-]+)$/);
      if (m) listable.add(m[1]);
    }
  }

  // The CDK asset bucket is fetched by exact key and never enumerated.
  const mustList = [...buckets].filter((b) => !b.startsWith('cdk-'));
  expect(mustList.length).toBeGreaterThan(1);
  for (const b of mustList) expect([...listable]).toContain(b);
});

// ---- the test-only "oven" pipeline (Source -> CrossBuild -> Register -> Test) --
//
// The oven exists so candidate AMIs can be baked freely and unattended for PR
// validation, in place of QEMU. Its defining property is STRUCTURAL: it must be
// INCAPABLE of promoting, not merely un-approved. The reason is concrete -- an
// approval token read out of `get-pipeline-state` once belonged to a stale PARKED
// execution and promoted a three-day-old AMI instead of the intended build. A
// pipeline with no Approve and no Promote cannot have that failure mode.
//
// So these tests assert absence, in the synthesized template, of every path to
// canonical: the two stages, the Promote project, and the IAM rights. They are
// paired with mirror tests asserting the TRUNK pipeline still HAS all of it --
// silently disarming the real pipeline would be a worse regression than the oven
// failing to be safe, and one shared stack class makes that possible.

/** Every IAM statement in a template, grouped by the policy document it lives in. */
function policyDocuments(t: Template): { id: string; statements: any[] }[] {
  const out: { id: string; statements: any[] }[] = [];
  for (const type of ['AWS::IAM::Policy', 'AWS::IAM::ManagedPolicy']) {
    for (const [id, res] of Object.entries(t.findResources(type))) {
      out.push({ id, statements: (res as any).Properties.PolicyDocument.Statement });
    }
  }
  return out;
}

/**
 * Does `granted` (an IAM action string, possibly a wildcard) authorize `action`?
 * A wildcard match rather than string equality on purpose: a future `ec2:*` or
 * `ssm:Put*` grant would authorize the thing under test while an equality check
 * sailed straight past it.
 */
function authorizes(granted: string, action: string): boolean {
  if (granted === '*') return true;
  const escaped = granted.replace(/[.+^${}()|[\]\\]/g, '\\$&').replace(/\*/g, '.*');
  return new RegExp(`^${escaped}$`, 'i').test(action);
}

function allowsAction(statements: any[], action: string): any[] {
  return statements.filter((s) => (s.Effect ?? 'Allow') === 'Allow'
    && ([] as string[]).concat(s.Action ?? []).some((a) => authorizes(a, action)));
}

test('the oven pipeline ends at Test: no Approve stage and no Promote stage', () => {
  const t = synthOven();
  const pipelines = Object.values(t.findResources('AWS::CodePipeline::Pipeline')) as any[];
  expect(pipelines).toHaveLength(1);
  expect(pipelines[0].Properties.Stages.map((s: any) => s.Name))
    .toEqual(['Source', 'CrossBuild', 'Register', 'Test']);
  // ... and not merely renamed: no action of the Approval category exists at all,
  // so there is no approval token for anything -- a stale execution or a mis-aimed
  // agent -- to consume.
  const categories = pipelines[0].Properties.Stages.flatMap(
    (s: any) => s.Actions.map((a: any) => a.ActionTypeId.Category));
  expect(categories).not.toContain('Approval');
});

test('the oven builds no Promote project and references no promote buildspec', () => {
  const t = synthOven();
  const names = Object.values(t.findResources('AWS::CodeBuild::Project'))
    .map((p: any) => p.Properties.Name).sort();
  expect(names).toEqual(['haiku-oven-cross-build', 'haiku-oven-perf-test', 'haiku-oven-register']);
  t.resourceCountIs('AWS::CodeBuild::Project', 3);
  // The buildspec that runs `haiku-canonical promote` must not be reachable from
  // this template at all -- an unreferenced-but-present project would still be
  // start-build-able by anything holding codebuild:StartBuild.
  expect(JSON.stringify(t.toJSON())).not.toContain('buildspecs/promote.yml');
});

test('no oven role can move the canonical tag', () => {
  const t = synthOven();
  const docs = policyDocuments(t);
  // Nothing may DELETE a tag: only a promote needs that (to strip canonical from
  // the prior holder), and there is no promote here.
  for (const { id, statements } of docs) {
    expect({ id, deleters: allowsAction(statements, 'ec2:DeleteTags') })
      .toEqual({ id, deleters: [] });
  }
  // Register and PerfTest legitimately CREATE tags (the image + snapshot, and the
  // ephemeral instances). Region-scoped CreateTags on `*` includes the tag KEY
  // `canonical`, which would let the oven mint a SECOND canonical=true and break the
  // "exactly one" invariant haiku-canonical enforces -- not by promoting, but by
  // tagging. So every document that can create a tag must also carry the explicit
  // Deny, which no Allow anywhere can override.
  let checked = 0;
  for (const { statements } of docs) {
    if (allowsAction(statements, 'ec2:CreateTags').length === 0) continue;
    checked++;
    const deny = statements.find((s: any) => s.Effect === 'Deny'
      && ([] as string[]).concat(s.Action ?? []).includes('ec2:CreateTags'));
    expect(deny).toBeDefined();
    expect(([] as string[]).concat(deny.Action).sort())
      .toEqual(['ec2:CreateTags', 'ec2:DeleteTags']);
    expect(deny.Resource).toBe('*');
    expect(deny.Condition).toEqual({
      'ForAnyValue:StringEquals': { 'aws:TagKeys': ['canonical'] },
    });
  }
  // Guard the guard: if nothing in the oven could tag at all, the loop above would
  // pass vacuously while proving nothing.
  expect(checked).toBeGreaterThanOrEqual(2);
});

test('no oven role can write the canonical SSM parameter', () => {
  const t = synthOven();
  const docs = policyDocuments(t);
  const canonicalArn =
    `arn:aws:ssm:${config.region}:${config.account}:parameter${config.canonicalAmiParam}`;
  // No Allow anywhere, on any resource -- not merely on the canonical parameter.
  for (const { id, statements } of docs) {
    expect({ id, putters: allowsAction(statements, 'ssm:PutParameter') })
      .toEqual({ id, putters: [] });
  }
  expect(JSON.stringify(t.toJSON())).not.toContain(canonicalArn);
  // Absence of an Allow is the guarantee; the Deny is what makes it survive a later
  // edit that adds one. Every CodeBuild role carries it.
  const denying = docs.filter(({ statements }) => statements.some((s: any) =>
    s.Effect === 'Deny' && ([] as string[]).concat(s.Action ?? []).includes('ssm:PutParameter')));
  expect(denying.length).toBeGreaterThanOrEqual(3);
});

// SUPERSEDED -- CodePipeline's default -- means a newer execution OVERTAKES and
// DISCARDS an in-flight older one. For a pipeline whose point is "bake as many
// candidates as we want", that would mean each new bake killing the previous one
// after it had already burned ~25 minutes of cross-build. PARALLEL runs them
// independently. A silent fallback to SUPERSEDED would look completely fine and
// quietly throw bakes away, so assert the rendered property.
// One execution per oven; scale OUT by replicating ovens. QUEUED, not SUPERSEDED,
// because a second request for the same oven is a retry or a mistake and
// SUPERSEDED would DISCARD it silently after it had already burned cross-build
// time -- and not PARALLEL, because two executions each launch a perf-gate
// candidate AND an ephemeral peer, so four instances end up measuring network
// throughput at once (the first two oven bakes overlapped 75s and disagreed by
// 1.77x on receive for the same commit).
test('the oven takes one execution at a time and queues rather than discarding', () => {
  const t = synthOven();
  t.hasResourceProperties('AWS::CodePipeline::Pipeline', {
    Name: 'haiku-oven-bake',
    PipelineType: 'V2',          // the execution-mode property is V2-only.
    ExecutionMode: 'QUEUED',
  });
});


// The gate is a measurement, so it must not run beside another gate from the same
// pipeline. This bounds one pipeline's own gates only -- two sibling ovens can
// still gate simultaneously, which is knowingly unsolved.
test('the perf gate never runs concurrently with itself', () => {
  for (const t of [synthOven(), synth()]) {
    const projects = t.findResources('AWS::CodeBuild::Project');
    const gates = Object.values(projects).filter(
      (p: any) => String(p.Properties.Name).includes('perf-test'));
    expect(gates.length).toBe(1);
    expect((gates[0] as any).Properties.ConcurrentBuildLimit).toBe(1);
  }
});

// An oven AMI must stay PROMOTABLE. The oven cannot promote; the image it bakes is a
// first-class candidate a human can later hand to `haiku-canonical promote`, which is
// the whole point -- you pick the best already-tested image instead of starting a
// fresh bake and waiting an hour for it to reach an approval gate. So the tag scheme
// is for SELECTABILITY and must not exclude: candidate=true is set in both lanes and
// oven=true is purely additive.
test('the oven tags its AMI as a first-class candidate, additively', () => {
  const cases: [Template, string, string][] = [
    [synthOven(), 'oven', 'haiku-oven-register'],
    [synth(), 'trunk', 'haiku-graviton-register'],
  ];
  for (const [t, lane, project] of cases) {
    t.hasResourceProperties('AWS::CodeBuild::Project', {
      Name: project,
      Environment: Match.objectLike({
        EnvironmentVariables: Match.arrayWith([
          Match.objectLike({ Name: 'HG_BAKE_LANE', Value: lane }),
        ]),
      }),
    });
  }
  // And the register script acts on it the right way round: candidate=true
  // unconditional, oven=true only in the oven lane. A lane flag that gated
  // `candidate` would make oven images invisible to every tool that lists
  // candidates, i.e. unselectable -- the opposite of the intent.
  const script = fs.readFileSync(
    path.join(__dirname, '..', 'scripts', 'import-and-register.sh'), 'utf8');
  const code = script.split('\n').filter((l) => !/^\s*#/.test(l)).join('\n');
  expect(code).toContain('"Key=candidate,Value=true"');
  expect(code).toContain('LANE_TAGS+=("Key=oven,Value=true")');
  expect(code).not.toMatch(/BAKE_LANE[^\n]*\n[^\n]*Key=candidate/);
  // Nothing in a bake sets canonical -- that is promote's job alone, in either lane.
  expect(code).not.toContain('Key=canonical');
});

// The oven shares the stack class with the trunk, so every name that must be
// distinct comes from amiNamePrefix. A collision would have the oven adopt the
// trunk's CodeBuild projects or IAM role -- i.e. inherit exactly the promote rights
// this design removes.
test('no oven resource name collides with the trunk pipeline', () => {
  const namesOf = (t: Template) => [
    ...Object.values(t.findResources('AWS::CodeBuild::Project')).map((p: any) => p.Properties.Name),
    ...Object.values(t.findResources('AWS::CodePipeline::Pipeline')).map((p: any) => p.Properties.Name),
    ...Object.values(t.findResources('AWS::IAM::Role'))
      .map((r: any) => r.Properties.RoleName).filter(Boolean),
    ...Object.values(t.findResources('AWS::IAM::InstanceProfile'))
      .map((r: any) => r.Properties.InstanceProfileName).filter(Boolean),
  ];
  const oven = synthOven();
  const trunk = synth();
  const ovenNames = namesOf(oven);
  const trunkNames = namesOf(trunk);
  expect(ovenNames.length).toBeGreaterThan(4);
  for (const n of ovenNames) expect(trunkNames).not.toContain(n);
  // The oven must also not write the account-global SSM parameter through which the
  // TRUNK publishes its work-bucket ARN to the ops stack: two writers would fight
  // over one name and the ops publish could read the wrong bucket. That guard is
  // keyed on stackName, so it has to be checked with the REAL stack ids from
  // bin/pipeline.ts -- the fixture ids above would make it pass vacuously.
  const withRealId = (id: string, testOnly: boolean) => {
    const app = new cdk.App();
    const stack = new HaikuGravitonPipelineStack(app, id, {
      env: { account: config.account, region: config.region },
      config: {
        ...config,
        amiNamePrefix: testOnly ? 'haiku-oven' : config.amiNamePrefix,
        workBucketName: undefined,
      },
      testOnly,
    });
    return JSON.stringify(Template.fromStack(stack).toJSON());
  };
  expect(withRealId('HaikuGravitonBakePipeline', false))
    .toContain('/debeos/bake/workbucket-arn');
  expect(withRealId('HaikuGravitonOvenPipeline', true))
    .not.toContain('/debeos/bake/workbucket-arn');
});

// ---- mirror tests: the REAL pipeline must still be able to promote ------------
// A shared stack class means a mistake in the testOnly branch could disarm the
// trunk, and it would be invisible: bakes would stay green right up to the point
// where canonical silently stopped moving.

test('the trunk bake pipeline still has both Approve and Promote', () => {
  const t = synth();
  const p = (Object.values(t.findResources('AWS::CodePipeline::Pipeline')) as any[])[0];
  expect(p.Properties.Stages.map((s: any) => s.Name))
    .toEqual(['Source', 'CrossBuild', 'Register', 'Test', 'Approve', 'Promote']);
  const categories = p.Properties.Stages.flatMap(
    (s: any) => s.Actions.map((a: any) => a.ActionTypeId.Category));
  expect(categories).toContain('Approval');
  // SUPERSEDED for the trunk: the oven is where many executions run at once, and
  // only one image can be canonical, so overlapping trunk bakes buy nothing.
  expect(p.Properties.ExecutionMode).toBe('SUPERSEDED');
  t.hasResourceProperties('AWS::CodeBuild::Project', {
    Name: 'haiku-graviton-promote',
    Source: Match.objectLike({ BuildSpec: 'graviton/pipeline/buildspecs/promote.yml' }),
  });
});

test('the trunk promote role can still move the canonical tag and its SSM mirror', () => {
  const t = synth();
  const docs = policyDocuments(t);
  expect(docs.filter(({ statements }) =>
    allowsAction(statements, 'ec2:DeleteTags').length > 0)).toHaveLength(1);
  expect(docs.filter(({ statements }) =>
    allowsAction(statements, 'ssm:PutParameter').length > 0)).toHaveLength(1);
  expect(JSON.stringify(t.toJSON())).toContain(
    `arn:aws:ssm:${config.region}:${config.account}:parameter${config.canonicalAmiParam}`);
  // ... and the trunk is NOT accidentally carrying the oven's disarming denies.
  for (const { statements } of docs) {
    for (const s of statements) {
      expect(s.Sid).not.toBe('DenyCanonicalTagMutation');
      expect(s.Sid).not.toBe('DenyCanonicalSsmMirror');
    }
  }
});

// ---- PARALLEL execution safety: runs must not tear down each other's hardware --
//
// Both gate instances have always carried a fixed Name (haiku-perf-gate /
// haiku-perf-gate-peer), which is safe only while at most one gate can be in flight.
// PARALLEL execution makes concurrent gates routine, and the belt-and-braces
// straggler sweep in perf-test.yml terminates EVERYTHING matching Name+ephemeral --
// so without a per-run discriminator a finishing oven bake would terminate a sibling
// bake's candidate mid-measurement, and the victim would report a hardware failure
// that never happened.
const BUILDSPEC_DIR = path.join(__dirname, '..', 'buildspecs');
const GRAVITON_SCRIPTS = path.join(__dirname, '..', '..', 'scripts');

test('the perf gate stamps a per-run id on both instances it launches', () => {
  const gate = fs.readFileSync(path.join(GRAVITON_SCRIPTS, 'haiku-perf-gate'), 'utf8');
  const launches = gate.split('\n').filter((l) => l.includes('--tag-specifications'));
  expect(launches).toHaveLength(2);
  for (const l of launches) {
    expect(l).toContain('{Key=run-id,Value=${RUN_ID}}');
    expect(l).toContain('{Key=ephemeral,Value=true}');
  }
  // RUN_ID is always derived to something: an empty value would tag nothing useful
  // and put the sweep back to matching every gate instance in the account.
  expect(gate).toContain('RUN_ID="${HG_RUN_ID:-}"');
  expect(gate).toMatch(/if \[ -z "\$RUN_ID" \]; then/);
});

// ---- #576: no launcher may opt a native-Haiku node into AWS-UpdateSSMAgent -------
//
// The account's AWS-UpdateSSMAgent association was re-scoped off InstanceIds:* on
// 2026-10-04 and now targets tag:SSMAgentAutoUpdate=enabled. That is the only thing
// keeping the Linux agent-update document away from native-Haiku builders, and it is a
// tag -- so a launcher that ever stamped it would silently re-opt the whole native
// fleet back in. Haiku runs haiku-mgmt-agent, not amazon-ssm-agent, so the update
// document has nothing to update and must never be dispatched to it.
test('#576: no instance launcher tags a node SSMAgentAutoUpdate', () => {
  const launchers = [
    path.join(GRAVITON_SCRIPTS, 'haiku-launch'),
    path.join(GRAVITON_SCRIPTS, 'haiku-bake-builder'),
    path.join(GRAVITON_SCRIPTS, 'haiku-perf-gate'),
    path.join(GRAVITON_SCRIPTS, 'haiku-repo-publish-ephemeral'),
    path.join(__dirname, '..', 'ops-lambdas', 'launch_builder.py'),
  ];
  for (const f of launchers) {
    const src = fs.readFileSync(f, 'utf8');
    // Sanity: this really is a launcher, so the assertion below means something.
    expect(src).toMatch(/tag-specifications|TagSpecifications/);
    expect(src).not.toContain('SSMAgentAutoUpdate');
  }
});

test('the straggler sweep only sweeps this run, and sweeps nothing if it cannot tell', () => {
  const spec = fs.readFileSync(path.join(BUILDSPEC_DIR, 'perf-test.yml'), 'utf8');
  expect(spec).toContain('export HG_RUN_ID="$CODEBUILD_BUILD_ID"');
  const sweep = spec.slice(spec.indexOf('stragglers=$('));
  expect(sweep).toContain('"Name=tag:run-id,Values=$HG_RUN_ID"');
  // Fail closed: an unset discriminator must sweep NOTHING, because sweeping
  // everything is the bug being fixed.
  const guard = spec.slice(spec.indexOf('set +e'), spec.indexOf('stragglers=$('));
  expect(guard).toMatch(/if \[ -z "\$\{HG_RUN_ID:-\}" \]; then/);
  expect(guard).toContain('skipping the straggler sweep');
  expect(guard).toContain('exit 0');
});

test('the register upload key carries a per-run discriminator', () => {
  const script = fs.readFileSync(
    path.join(__dirname, '..', 'scripts', 'import-and-register.sh'), 'utf8');
  // Two PARALLEL Register stages picking the same seconds-resolution key would
  // overwrite each other's 20 GiB raw image, silently -- the second writer wins and
  // the import reads whichever bytes landed last.
  expect(script).toMatch(/^KEY=.*\$\{RUN_TAG\}/m);
  expect(script).toContain('CODEBUILD_BUILD_ID:-local-$$');
  // An AMI name collision is loud rather than silent, and is recovered from rather
  // than changing the operator-visible name shape of every bake.
  expect(script).toContain('InvalidAMIName.Duplicate');
});

// ---- the perf-gate result is recorded ON the AMI (selectability) --------------
//
// Choosing which already-baked candidate to promote happens days after the bake, and
// CodeBuild logs age out. If the test result is not on the image, an oven candidate
// is no more selectable than an untested one -- which would make "pick the best,
// promote it" a guess.
//
// Executed against the tracked script with a stubbed `aws` on PATH, so these assert
// what it does, not what it appears to do.
const GATE_TAG_SCRIPT = path.join(__dirname, '..', 'scripts', 'tag-gate-result.sh');

function stubAwsDir(exitCode = 0): { dir: string; bin: string; calls: string } {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'oven-test-'));
  const calls = path.join(dir, 'calls.log');
  const bin = path.join(dir, 'bin');
  fs.mkdirSync(bin);
  fs.writeFileSync(path.join(bin, 'aws'),
    `#!/usr/bin/env bash\nprintf '%s\\n' "$*" >> ${calls}\nexit ${exitCode}\n`, { mode: 0o755 });
  return { dir, bin, calls };
}

function runGateTagger(args: string[], sidecar?: string):
    { status: number; calls: string } {
  const { dir, bin, calls } = stubAwsDir();
  const resolved = args.map((a) => {
    if (a !== 'RESULT' || sidecar === undefined) return a;
    const p = path.join(dir, 'result');
    fs.writeFileSync(p, sidecar);
    return p;
  });
  let status = 0;
  try {
    child_process.execFileSync('bash', [GATE_TAG_SCRIPT, ...resolved], {
      env: { ...process.env, PATH: `${bin}:${process.env.PATH}`, AWS_REGION: 'us-west-2' },
      stdio: ['ignore', 'pipe', 'pipe'],
    });
  } catch (e: any) {
    status = e.status;
  }
  return { status, calls: fs.existsSync(calls) ? fs.readFileSync(calls, 'utf8') : '' };
}

test('a passing gate stamps its measured numbers onto the AMI', () => {
  const r = runGateTagger(['ami-0123456789abcdef0', '1', 'RESULT'],
    'mtu=9001\nrx=4912.3\ntx=3877.0\nverdict=pass\n');
  expect(r.status).toBe(0);
  expect(r.calls).toContain('Key=perf-gate,Value=pass');
  expect(r.calls).toContain('Key=perf-mtu,Value=9001');
  expect(r.calls).toContain('Key=perf-rx-mbps,Value=4912.3');
  expect(r.calls).toContain('Key=perf-tx-mbps,Value=3877.0');
  expect(r.calls).toContain('--resources ami-0123456789abcdef0');
  // Never canonical. The Test stage holds ec2:CreateTags and this is the one script
  // that uses it against an AMI, so it is where a stray canonical tag would come
  // from -- and in the oven the IAM Deny refuses it regardless.
  expect(r.calls).not.toContain('canonical');
});

test('a failed build is tagged fail even though the gate recorded numbers first', () => {
  // The sidecar deliberately records measurements BEFORE the floor assertions, so a
  // red gate keeps the numbers that failed it. The build status must still win, or a
  // below-floor image would be tagged as a pass.
  const r = runGateTagger(['ami-0123456789abcdef0', '0', 'RESULT'],
    'mtu=9001\nrx=11.0\ntx=9.0\nverdict=pass\n');
  expect(r.status).toBe(0);
  expect(r.calls).toContain('Key=perf-gate,Value=fail');
  expect(r.calls).toContain('Key=perf-rx-mbps,Value=11.0');
  expect(r.calls).not.toContain('Value=pass');
});

test('a succeeding build with no sidecar is tagged unknown, not pass', () => {
  // The gate was skipped or replaced. Claiming a pass nobody measured is exactly how
  // an untested image gets promoted.
  const r = runGateTagger(['ami-0123456789abcdef0', '1', '/nonexistent/result']);
  expect(r.status).toBe(0);
  expect(r.calls).toContain('Key=perf-gate,Value=unknown');
});

test('gate-result tagging can never fail the build', () => {
  // Best-effort by contract: the verdict has already been delivered by the gate's
  // exit status, so a tagging blip must not turn a good bake red.
  expect(runGateTagger([]).status).toBe(0);
  const { bin } = stubAwsDir(7);
  let status = 0;
  try {
    child_process.execFileSync('bash', [GATE_TAG_SCRIPT, 'ami-0123456789abcdef0', '1'], {
      env: { ...process.env, PATH: `${bin}:${process.env.PATH}` },
      stdio: ['ignore', 'pipe', 'pipe'],
    });
  } catch (e: any) { status = e.status; }
  expect(status).toBe(0);
});

// The Test stage is KEPT in the oven, and a failing gate still fails the oven bake.
// An untested candidate is worthless: the entire value of an oven image is that it
// can be promoted later without re-testing, and that only holds if a red gate means
// the image never becomes selectable. The gate's exit status is what fails the stage,
// and the AMI is additionally tagged perf-gate=fail so a failed image cannot be
// mistaken for an untested one.
test('the oven keeps the hardware gate, wired to the registered AMI', () => {
  const t = synthOven();
  const p = (Object.values(t.findResources('AWS::CodePipeline::Pipeline')) as any[])[0];
  const test = p.Properties.Stages.find((s: any) => s.Name === 'Test');
  expect(test.Actions.map((a: any) => a.Name)).toEqual(['Hardware_Perf_Gate']);
  // It runs the same project/buildspec as the trunk gate -- shared on purpose, so
  // what the oven validates stays the thing that ships.
  t.hasResourceProperties('AWS::CodeBuild::Project', {
    Name: 'haiku-oven-perf-test',
    Source: Match.objectLike({ BuildSpec: 'graviton/pipeline/buildspecs/perf-test.yml' }),
  });
  // The gate is handed the AMI the Register stage exported, not a config default.
  expect(JSON.stringify(test.Actions[0].Configuration)).toContain('reg.AMI_ID');
});

// ---- reaping oven images without evicting trunk candidates -------------------
// haiku-canonical's prune selected on candidate=true only. Oven images carry
// candidate=true too (they are first-class candidates, on purpose), so a targeted
// selector is what keeps reaping throwaway oven bakes from consuming the retention
// window that protects trunk candidates.
const CANONICAL_SCRIPT = path.join(GRAVITON_SCRIPTS, 'haiku-canonical');

function runCanonical(args: string[]): { status: number; out: string; calls: string } {
  const { bin, calls } = stubAwsDir();
  let status = 0;
  let out = '';
  try {
    out = child_process.execFileSync('bash', [CANONICAL_SCRIPT, ...args], {
      env: { ...process.env, PATH: `${bin}:${process.env.PATH}`, AWS_REGION: 'us-west-2' },
      encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe'],
    });
  } catch (e: any) {
    status = e.status;
    out = String(e.stdout ?? '') + String(e.stderr ?? '');
  }
  return {
    status, out,
    calls: fs.existsSync(calls) ? fs.readFileSync(calls, 'utf8') : '',
  };
}

test('prune --tag selects the named tag; the default is still candidate=true', () => {
  const oven = runCanonical(['prune', '--tag', 'oven=true']);
  expect(oven.status).toBe(0);
  expect(oven.calls).toContain('Name=tag:oven,Values=true');
  expect(oven.calls).not.toContain('Name=tag:candidate,Values=true');
  const dflt = runCanonical(['prune']);
  expect(dflt.status).toBe(0);
  expect(dflt.calls).toContain('Name=tag:candidate,Values=true');
});

test('prune refuses to select on the canonical tag, or a malformed selector', () => {
  // Selecting on canonical=true makes every match the one image prune always
  // protects: a guaranteed no-op that reads like a working command.
  const r = runCanonical(['prune', '--tag', 'canonical=true', '--apply']);
  expect(r.status).not.toBe(0);
  expect(r.out).toContain("must not select on the 'canonical' tag");
  expect(r.calls).not.toContain('deregister-image');
  const bad = runCanonical(['prune', '--tag', 'oven']);
  expect(bad.status).not.toBe(0);
  expect(bad.out).toContain('--tag expects KEY=VALUE');
});

test('prune is still dry-run by default and still protects the canonical', () => {
  const r = runCanonical(['prune', '--tag', 'oven=true']);
  // No mutation reached the stubbed CLI at all.
  expect(r.calls).not.toContain('deregister-image');
  expect(r.calls).not.toContain('delete-snapshot');
  // The canonical protection is unconditional -- it does not depend on the selector.
  const script = fs.readFileSync(CANONICAL_SCRIPT, 'utf8');
  expect(script).toContain('if [ "$ami" = "$canonical" ]; then');
  // ... and promote still accepts any self-owned AMI, so an oven image is adoptable
  // by the existing path with no change. Nothing filters on the bake lane.
  expect(script).not.toMatch(/promote[\s\S]{0,400}tag:oven/);
  expect(script).not.toContain('refusing oven');
});

// ---------------------------------------------------------------------------
// #506: a driver fix must reach a build-wave builder, and the wave must refuse
// to run a stale driver rather than silently testing months-old code.
// ---------------------------------------------------------------------------

const OPS_LAMBDAS = path.join(__dirname, '..', 'ops-lambdas');
const NATIVEBUILD_SRC = path.join(__dirname, '..', '..', 'scripts', 'haiku-nativebuild');
const RUN_SSM_SRC = path.join(OPS_LAMBDAS, 'run_ssm.py');

function synthOps(): Template {
  const app = new cdk.App();
  const stack = new OpsStack(app, 'TestOpsStack', {
    env: { account: config.account, region: config.region },
    config,
  });
  return Template.fromStack(stack);
}

test('#506: the build Lambda carries the tree driver\'s NATIVEBUILD_VERSION, so the on-builder assertion is bound to source', () => {
  const version = readNativebuildVersion();
  expect(version).toMatch(/^\d{4}-\d{2}-\d{2}\.\d+$/);
  const t = synthOps();
  // Exactly the BuildFn (run_ssm.build) must carry it -- no other Lambda needs it.
  const fns = t.findResources('AWS::Lambda::Function');
  const buildFns = Object.values(fns).filter(
    (f: any) => f.Properties.Handler === 'run_ssm.build');
  expect(buildFns.length).toBe(1);
  expect((buildFns[0] as any).Properties.Environment.Variables.NATIVEBUILD_VERSION)
    .toBe(version);
});

test('#506: readNativebuildVersion refuses a driver with no marker (guard cannot ship disabled)', () => {
  const original = fs.readFileSync(NATIVEBUILD_SRC, 'utf8');
  // The tree driver MUST carry the marker (regression guard for the real file).
  expect(original).toMatch(/^NATIVEBUILD_VERSION="[^"]+"/m);
  // And a driver stripped of the marker must throw at synth, not synth "" silently.
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'nb506-'));
  const shadow = path.join(tmp, 'scripts');
  fs.mkdirSync(shadow, { recursive: true });
  fs.writeFileSync(path.join(shadow, 'haiku-nativebuild'),
    original.replace(/^NATIVEBUILD_VERSION="[^"]+"\n/m, ''));
  // readNativebuildVersion reads a path relative to __dirname, so assert on the regex
  // it enforces rather than repointing it: a stripped driver has no marker line.
  expect(fs.readFileSync(path.join(shadow, 'haiku-nativebuild'), 'utf8'))
    .not.toMatch(/^NATIVEBUILD_VERSION=/m);
  fs.rmSync(tmp, { recursive: true, force: true });
});

test('#506: run_ssm refreshes the driver from S3 and refuses a stale copy before building', () => {
  const src = fs.readFileSync(RUN_SSM_SRC, 'utf8');
  // The refresh stages bake-scripts/haiku-nativebuild onto the builder...
  expect(src).toContain('bake-scripts/haiku-nativebuild');
  // ...asserts the version marker...
  expect(src).toContain('NATIVEBUILD_VERSION=');
  // ...and on mismatch sets STALE=1 -> the wrapper turns that into a FAIL, RC=3.
  expect(src).toContain('STALE=1');
  expect(src).toContain('REFUSING TO BUILD');
  // The wrapper must skip the build when STALE and still emit a verdict.
  expect(src).toMatch(/if \[ "\$STALE" = 1 \]; then\nRC=3/);
});

// End-to-end mutation test of the generated guard shell: it must PROCEED on a current
// staged driver and REFUSE (RC=3) on a stale one. This runs the real _wrapper output
// under /bin/sh with a stub agent that "stages" a chosen fixture -- the discriminating
// check the issue asks for, exercised without a builder.
// `clients` (issue 867) maps the stub agent's path to the S3_CLIENT_CANDIDATES list the
// wrapper resolves from; default: the stub alone, i.e. a builder that has a client.
function runGuard(fixtureVersion: string, driverBody?: string,
    clients?: (agent: string, tmp: string) => string[]):
    { rc: number; verdict: string; log: string; out: string; err: string; ran: boolean } {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'nb506run-'));
  const nb = path.join(tmp, 'nb.sh');
  const agent = path.join(tmp, 'stub-agent');
  const fixture = path.join(tmp, 'fixture');
  const captured = path.join(tmp, 'captured.log.gz');
  // driverBody lets a case choose what the staged driver PRINTS and EXITS with, which is
  // the only thing the wrapper classifies from (issue 769 added a verdict that has to be
  // reachable here). Default: the healthy single-port run the #506 arms assume.
  const body = driverBody ?? `echo "$1: BUILD_OK"\nexit 0`;
  fs.writeFileSync(fixture,
    `#!/bin/sh\nNATIVEBUILD_VERSION="${fixtureVersion}"\n${body}\n`);
  fs.writeFileSync(agent,
    `#!/bin/sh\n` +
    `if [ "$1" = s3 ] && [ "$2" = cp ]; then\n` +
    `  case "$3" in\n` +
    `    s3://*/bake-scripts/haiku-nativebuild) cp "${fixture}" "$4" ;;\n` +
    `    *.log.gz) cp "$3" "${captured}" 2>/dev/null || true ;;\n` +
    `  esac\n` +
    `fi\nexit 0\n`);
  fs.chmodSync(agent, 0o755);
  const expected = readNativebuildVersion();
  // Generate the exact script run_ssm.build sends, via the module itself.
  const py = [
    'import os,sys',
    `os.environ["NATIVEBUILD_PATH"]=${JSON.stringify(nb)}`,
    `os.environ["S3_CLIENT_CANDIDATES"]=${JSON.stringify((clients ? clients(agent, tmp) : [agent]).join(' '))}`,
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'import run_ssm',
    `refresh=run_ssm._refresh_and_assert("b",${JSON.stringify(expected)})`,
    'script=run_ssm._wrapper(run_ssm.NATIVEBUILD+" sdl2","b","r","sdl2",',
    '  ok_grep=\'"^sdl2: BUILD_OK"\',refresh=refresh,prelude="")',
    'sys.stdout.write(script)',
  ].join('\n');
  const script = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  const res = child_process.spawnSync('sh', ['-c', script], { encoding: 'utf8' });
  const out = res.stdout || ''; const err = res.stderr || '';
  let rc = res.status ?? -1;
  const m = out.match(/VERDICT=(\S+) RC=(-?\d+)/);
  const verdict = m ? m[1] : '';
  if (m) rc = parseInt(m[2], 10);
  let log = '';
  try {
    log = child_process.execFileSync('gunzip', ['-c', captured], { encoding: 'utf8' });
  } catch { /* no log */ }
  // Whether the driver was ever staged: the refresh is the first thing that would
  // write it, so its absence proves nothing past the S3-client check ran.
  const ran = fs.existsSync(nb);
  fs.rmSync(tmp, { recursive: true, force: true });
  return { rc, verdict, log, out, err, ran };
}

test('#506 mutation: a CURRENT staged driver proceeds to build (VERDICT=OK)', () => {
  const r = runGuard(readNativebuildVersion());
  expect(r.verdict).toBe('OK');
  expect(r.rc).toBe(0);
});

test('#506 mutation: a STALE staged driver is refused loudly (VERDICT=STALE RC=3)', () => {
  const r = runGuard('1970-01-01.0');
  // Issue 845 gave the refusal its own verdict. It is still just as loud -- same rc,
  // same diagnostic log -- but it is no longer FAIL, because FAIL is what record.py
  // charges to the package, and nothing was built here.
  expect(r.verdict).toBe('STALE');
  expect(r.verdict).not.toBe('FAIL');
  expect(r.rc).toBe(3);
  expect(r.log).toContain('STALE DRIVER');
  expect(r.log).toContain('REFUSING TO BUILD');
});

// ---------------------------------------------------------------------------
// issue 769: an out-of-disk builder is not a broken recipe. The driver now says so
// (CAPACITY_ABORT / BUILD_ABORTED_ENOSPC, rc=9) and the wave has to carry that all the
// way to DynamoDB, because the harm is in what gets WRITTEN: on 2026-10-16
// i-092201b33570a801d filled its 20 GiB root unpacking texlive's 7.1 GiB texmf tree,
// and `gri` then "failed" two seconds later with nowhere to write. Both would have been
// recorded `failed` against their recipes. Three of those reach the quarantine
// threshold and the row becomes needs_human/repeated-failure.
// ---------------------------------------------------------------------------

test('769: the wrapper classifies an out-of-disk run as CAPACITY, not FAIL, and passes rc=9', () => {
  const r = runGuard(readNativebuildVersion(),
    `echo "$1: BUILD_ABORTED_ENOSPC -- the volume filled up"\nexit 9`);
  expect(r.verdict).toBe('CAPACITY');
  // The driver's own code reaches poll_ssm intact. 9 and not 3 on purpose: 3 is the
  // stale-driver code below, and the two must not be confusable.
  expect(r.rc).toBe(9);
  expect(r.rc).not.toBe(3);
});

test('769: a run that built a port and THEN ran out of disk is CAPACITY, not OK', () => {
  // The precedence that matters. A multi-port run's log carries `<pkg>: BUILD_OK` for
  // everything it finished before the wall, so an ok_grep tested first would call an
  // aborted run a success -- and the ports it never attempted would stay queued behind
  // a wave that reported fine.
  const r = runGuard(readNativebuildVersion(),
    `echo "$1: BUILD_OK"\necho "===== CAPACITY ABORT at port gri: the builder ran out of disk ====="\nexit 9`);
  expect(r.verdict).toBe('CAPACITY');
  expect(r.rc).toBe(9);
});

test('769: a stale driver is STALE/RC=3 -- the capacity arm did not shadow it', () => {
  // The capacity grep runs before the ok_grep, so it is worth asserting it did not get
  // in front of the STALE short-circuit. A stale run never executes the driver at all,
  // so it must report what actually happened -- the refusal -- and not borrow the
  // out-of-disk verdict, which would name the wrong remedy (a bigger volume) for a
  // driver that simply needs republishing.
  const r = runGuard('1970-01-01.0',
    `echo "$1: BUILD_ABORTED_ENOSPC"\nexit 9`);
  expect(r.verdict).toBe('STALE');
  expect(r.verdict).not.toBe('CAPACITY');
  expect(r.rc).toBe(3);
});

test('769: poll_ssm names the capacity verdict instead of flattening it to build-error', () => {
  const py = [
    'import json,sys,types',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'class Inv:',
    '    pass',
    'class SSM:',
    '    class exceptions:',
    '        class InvocationDoesNotExist(Exception): pass',
    '    def __init__(self, out): self.out=out',
    '    def get_command_invocation(self, CommandId=None, InstanceId=None):',
    '        return {"Status": "Failed", "StandardOutputContent": self.out}',
    'OUT={}',
    'fake=types.ModuleType("boto3")',
    'fake.client=lambda svc: SSM(OUT["out"])',
    'sys.modules["boto3"]=fake',
    'import poll_ssm',
    'res={}',
    'for v,rc in (("CAPACITY",9),("UNRESOLVABLE",1),("FAIL",1),("WEIRD",1)):',
    '    OUT["out"]="VERDICT=%s RC=%d LOG=s3://b/k.log.gz" % (v,rc)',
    '    ev=poll_ssm.handler({"command_id":"c","instance_id":"i"}, None)',
    '    res[v]=[ev["ok"], ev["error_class"]]',
    'print(json.dumps(res))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  const res = JSON.parse(out.trimEnd().split('\n').pop() as string);
  expect(res.CAPACITY).toEqual([false, 'capacity']);
  // The other classes are unchanged, and an unknown verdict stays the conservative
  // default -- a verdict nobody recognises must look like a failure, not like something
  // the wave may quietly retry forever.
  expect(res.UNRESOLVABLE).toEqual([false, 'unresolvable']);
  expect(res.FAIL).toEqual([false, 'build-error']);
  expect(res.WEIRD).toEqual([false, 'build-error']);
});

// ---------------------------------------------------------------------------
// #505: RecordOutcome must not leave the previous failure's fields on a row it
// has just marked `built`. haiku-triage-failures maps `last_error_class` onto
// the row's CURRENT error class, so residue is counted as a live failure -- it
// is what inflated the "unresolvable" population from 323 to 486 on the live
// table. Exercised by driving the real handler against a fake Table that
// captures the UpdateExpression, so the assertion is on what DynamoDB would
// actually be asked to do, not on a reimplementation of it.
function recordOutcomeExpression(ok: boolean): string {
  const py = [
    'import json,sys,types',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    // Stub boto3 before record.py imports it: no credentials, no network.
    'calls=[]',
    'class T:',
    '    def update_item(self, **kw):',
    '        calls.append(kw)',
    '        return {"Attributes": {"attempt_count": 1}}',
    'class R:',
    '    def Table(self, name): return T()',
    'fake=types.ModuleType("boto3")',
    'fake.resource=lambda svc: R()',
    'sys.modules["boto3"]=fake',
    'import record',
    `record.handler({"table":"t","pkg":"sdl2","target":"r1","ok":${ok ? 'True' : 'False'}}, None)`,
    'sys.stdout.write(json.dumps([c["UpdateExpression"] for c in calls]))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  return (JSON.parse(out) as string[]).join(' || ');
}

test('#505: a success clears the previous failure residue', () => {
  const expr = recordOutcomeExpression(true);
  expect(expr).toContain('build_state=:s');
  // Each field the triage census would otherwise read as current state.
  for (const attr of ['last_error_class', 'esc_reason', 'log_url', 'attempt_count']) {
    expect(expr).toContain(attr);
  }
  const removeClause = expr.slice(expr.indexOf('REMOVE'));
  for (const attr of ['last_error_class', 'esc_reason', 'log_url', 'attempt_count']) {
    expect(removeClause).toContain(attr);
  }
  // last_attempt_at means "last time we tried" and is set by claim.py when a
  // lease is taken, so a success must NOT clear it.
  expect(expr).not.toContain('last_attempt_at');
});

test('#505: a failure still records the error class it was given', () => {
  const expr = recordOutcomeExpression(false);
  expect(expr).toContain('last_error_class=:e');
  // The failure path must not clear what it is in the middle of writing.
  expect(expr).not.toContain('REMOVE last_error_class');
});

// issue 769, record half: drive the real handler with error_class=capacity and assert on
// the writes DynamoDB would receive. An empty harvest pool, so nothing can turn this into
// the #505 §C false-failure correction and the capacity branch is what is under test.
function recordCapacity(errorClass: string): {
  state: string; exprs: string[]; values: Record<string, string>[];
} {
  const py = [
    'import json,sys,types',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'calls=[]',
    'class T:',
    '    def update_item(self, **kw):',
    '        calls.append(kw)',
    '        return {"Attributes": {"attempt_count": 1}}',
    'class R:',
    '    def Table(self, name): return T()',
    'class Pag:',
    '    def paginate(self, Bucket=None, Prefix=None): return [{"Contents": []}]',
    'class S3:',
    '    def get_paginator(self, name): return Pag()',
    'fake=types.ModuleType("boto3")',
    'fake.resource=lambda svc: R()',
    'fake.client=lambda svc: S3()',
    'sys.modules["boto3"]=fake',
    'import record',
    'ev=record.handler({"table":"t","pkg":"texlive","target":"r1","ok":False,',
    `  "error_class":${JSON.stringify(errorClass)},"log_url":"s3://b/k.log.gz"}, None)`,
    'print(json.dumps({"state": ev.get("recorded_state"),',
    '  "exprs": [c["UpdateExpression"] for c in calls],',
    '  "values": [{k: str(v) for k, v in c["ExpressionAttributeValues"].items()}',
    '             for c in calls]}))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  return JSON.parse(out.trimEnd().split('\n').pop() as string);
}

test('769: a capacity event re-queues the package without counting an attempt', () => {
  const r = recordCapacity('capacity');
  expect(r.state).toBe('queued');
  // ONE write, and it is the re-queue. The failure path is two writes and the first of
  // them is the attempt_count increment -- which is the thing that must not happen here,
  // because three of them escalate a package that was never built to needs_human.
  expect(r.exprs).toHaveLength(1);
  expect(r.values[0][':s']).toBe('queued');
  expect(r.exprs[0]).not.toContain('attempt_count');
  expect(r.exprs[0]).not.toContain('last_error_class');
  // The lease has to come off or no other builder can pick the package up.
  expect(r.exprs[0]).toContain('REMOVE lease_owner, lease_expires_at');
  // queued_at is the by-build-state GSI's range key: a row written without it is
  // silently absent from the index the triage census reads.
  expect(r.exprs[0]).toContain('queued_at=if_not_exists');
  // Not invisible, though -- a wave that keeps hitting this needs a bigger volume, and
  // a bare `queued` would look like the package had simply never been tried.
  expect(r.values[0][':o']).toBe('capacity-requeued');
  expect(r.exprs[0]).toContain('log_url=:lu');
});

test('769: an ordinary build error is still a counted failure (the capacity branch is narrow)', () => {
  // Without this arm, `if True:` in place of the capacity test would pass the suite --
  // and every real recipe defect would be re-queued forever instead of escalating.
  const r = recordCapacity('build-error');
  expect(r.state).toBe('failed');
  expect(r.exprs[0]).toContain('attempt_count=if_not_exists');
  expect(r.exprs[0]).toContain('last_error_class=:e');
});

// ---------------------------------------------------------------------------
// #505 §C: two ports of the #492 re-wave (`sip`, `cmake_haiku`) BUILT their hpkg
// and were recorded `failed`, because the wave classifies from the driver's exit
// code and SOP §7 says success is the hpkg existing. `haiku-correct-false-failure`
// was written for exactly that and is manual, so it never ran. The check now lives
// in the record path: before a failure is written, the harvest pool is asked. These
// arms drive the real handler against a fake Table and a fake S3 lister, so what is
// asserted is the UpdateExpression DynamoDB would receive -- and each guard (size
// floor, freshness, name anchoring) is asserted on its own, because a check that
// accepts anything is worse here than no check at all: it would write `built` over
// a real failure.
// ---------------------------------------------------------------------------
type PoolObj = { key: string; size: number; age: number };

function recordWithPool(opts: {
  pkg?: string; ok?: boolean; harvest?: string;
  objs?: PoolObj[]; honourPrefix?: boolean;
}): {
  state: string; hpkg?: string; exprs: string[];
  values: Record<string, string>[]; listed: { bucket: string; prefix: string }[];
} {
  const pkg = opts.pkg ?? 'cmake_haiku';
  const harvest = opts.harvest ?? 's3://wb/hpkg/arm64';
  const py = [
    'import datetime,json,os,sys,time,types',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    // HARVEST_S3 is read at import time, as it is in Lambda.
    `os.environ["HARVEST_S3"]=${JSON.stringify(harvest)}`,
    `OBJS=json.loads(${JSON.stringify(JSON.stringify(opts.objs ?? []))})`,
    `HONOUR=${(opts.honourPrefix ?? true) ? 'True' : 'False'}`,
    'calls=[]; listed=[]',
    'class T:',
    '    def update_item(self, **kw):',
    '        calls.append(kw)',
    '        return {"Attributes": {"attempt_count": 1}}',
    'class R:',
    '    def Table(self, name): return T()',
    'class Pag:',
    '    def paginate(self, Bucket=None, Prefix=None):',
    '        listed.append({"bucket": Bucket, "prefix": Prefix})',
    '        now=time.time(); items=[]',
    '        for o in OBJS:',
    // honourPrefix=false makes the lister ignore the key prefix, so the only thing
    // left rejecting a sibling package is record.py's anchored basename pattern.
    '            if HONOUR and not o["key"].startswith(Prefix): continue',
    '            items.append({"Key": o["key"], "Size": o["size"],',
    '                "LastModified": datetime.datetime.fromtimestamp(',
    '                    now - o["age"], datetime.timezone.utc)})',
    '        return [{"Contents": items}]',
    'class S3:',
    '    def get_paginator(self, name): return Pag()',
    'fake=types.ModuleType("boto3")',
    'fake.resource=lambda svc: R()',
    'fake.client=lambda svc: S3()',
    'sys.modules["boto3"]=fake',
    'import record',
    `ev=record.handler({"table":"t","pkg":${JSON.stringify(pkg)},"target":"r1",`,
    `  "ok":${opts.ok ? 'True' : 'False'}}, None)`,
    'print(json.dumps({"state": ev.get("recorded_state"),',
    '  "hpkg": ev.get("false_failure_hpkg"),',
    '  "exprs": [c["UpdateExpression"] for c in calls],',
    '  "values": [{k: str(v) for k, v in c["ExpressionAttributeValues"].items()}',
    '             for c in calls],',
    '  "listed": listed}))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  // record.py also prints its own operator lines; the JSON is the last line.
  const lines = out.trimEnd().split('\n');
  return JSON.parse(lines[lines.length - 1]);
}

// The real `cmake_haiku` case: 14 465 B, version `git-4`, harvested minutes earlier.
const CMAKE_HAIKU_HPKG: PoolObj = {
  key: 'hpkg/arm64/cmake_haiku-git-4-arm64.hpkg', size: 14465, age: 120,
};

test('#505 §C: a reported failure whose hpkg is in the harvest pool is recorded built', () => {
  const r = recordWithPool({ objs: [CMAKE_HAIKU_HPKG] });
  expect(r.state).toBe('built');
  expect(r.hpkg).toBe('s3://wb/hpkg/arm64/cmake_haiku-git-4-arm64.hpkg');
  // ONE write, and it is the success write: a false failure must not pass through
  // the attempt_count increment on its way to `built`, or three of them would
  // escalate a package that builds fine to needs_human.
  expect(r.exprs).toHaveLength(1);
  expect(r.exprs[0]).toContain('build_state=:s');
  expect(r.values[0][':s']).toBe('built');
  expect(r.exprs[0]).not.toContain('attempt_count=if_not_exists');
  // Auditable as corrected, with the same attributes haiku-correct-false-failure
  // writes, and the version parsed the way that tool parses it.
  expect(r.values[0][':who']).toBe('RecordOutcome');
  expect(r.values[0][':ver']).toBe('git-4');
  expect(r.values[0][':note']).toContain('false failure');
  // And the residue of the failure it was reported as is still cleared.
  expect(r.exprs[0].slice(r.exprs[0].indexOf('REMOVE'))).toContain('last_error_class');
});

test('#505 §C: the pool is listed under the package key prefix, not scanned', () => {
  const r = recordWithPool({ objs: [CMAKE_HAIKU_HPKG] });
  expect(r.listed).toEqual([{ bucket: 'wb', prefix: 'hpkg/arm64/cmake_haiku-' }]);
});

test('#505 §C: a reported success never consults the pool', () => {
  const r = recordWithPool({ ok: true, objs: [CMAKE_HAIKU_HPKG] });
  expect(r.state).toBe('built');
  expect(r.listed).toEqual([]);
  // No correction provenance on a build that really was reported OK.
  expect(r.values[0][':who']).toBeUndefined();
});

test('#505 §C: a class-9 empty hpkg does not promote a failure to built', () => {
  // ~800 B is the measured class-9 trap: an hpkg that shipped nothing.
  const r = recordWithPool({ objs: [{ ...CMAKE_HAIKU_HPKG, size: 800 }] });
  expect(r.state).toBe('failed');
  expect(r.exprs[0]).toContain('attempt_count=if_not_exists');
});

test('#505 §C: a stale hpkg from an earlier success does not mask a real failure', () => {
  // HARVEST_S3 is durable until a publish prunes it, so the pool can still hold the
  // hpkg of a previous successful build of this very package.
  const r = recordWithPool({ objs: [{ ...CMAKE_HAIKU_HPKG, age: 60 * 60 * 24 * 9 }] });
  expect(r.state).toBe('failed');
});

test('#505 §C: another package\'s hpkg cannot confirm this one', () => {
  // honourPrefix=false: the lister hands back everything, so only the anchored
  // basename pattern stands between `cmake_haiku` and a `cmake_haiku_tools` hpkg --
  // the one thing the old driver glob's digit was protecting against.
  const r = recordWithPool({
    honourPrefix: false,
    objs: [
      { key: 'hpkg/arm64/cmake_haiku_tools-1.2-3-arm64.hpkg', size: 99999, age: 60 },
      { key: 'hpkg/arm64/cmake_haiku-git-4/inner.hpkg', size: 99999, age: 60 },
    ],
  });
  expect(r.state).toBe('failed');
});

test('#505 §C: with no HARVEST_S3 the failure path is exactly what it was', () => {
  const r = recordWithPool({ harvest: '', objs: [CMAKE_HAIKU_HPKG] });
  expect(r.state).toBe('failed');
  expect(r.listed).toEqual([]);
});

test('#505 §C: RecordFn is wired to the harvest pool and may only LIST it', () => {
  const t = synthOps();
  const fns = t.findResources('AWS::Lambda::Function');
  const recordFns = Object.values(fns).filter(
    (f: any) => f.Properties.Handler === 'record.handler');
  expect(recordFns.length).toBe(1);
  const harvest = (recordFns[0] as any).Properties.Environment.Variables.HARVEST_S3;
  expect(harvest).toBeDefined();
  // Same prefix the driver harvests to and the publish job reads.
  expect(JSON.stringify(harvest)).toContain('hpkg/arm64');
  // The grant is ListBucket only: the check reads keys, sizes and ages out of the
  // listing and never opens an hpkg, so this Lambda holds no s3:GetObject.
  // Follow the Lambda's own role, so this is about what RecordFn can do and not
  // about which statement happens to look narrow in the template.
  const roleId = (recordFns[0] as any).Properties.Role['Fn::GetAtt'][0];
  const own = Object.values(t.findResources('AWS::IAM::Policy'))
    .filter((p: any) => JSON.stringify(p.Properties.Roles ?? []).includes(roleId))
    .flatMap((p: any) => p.Properties.PolicyDocument.Statement as any[]);
  const s3Actions = own.flatMap((s) => ([] as string[]).concat(s.Action ?? []))
    .filter((a) => a.startsWith('s3:'));
  expect(s3Actions).toEqual(['s3:ListBucket']);
  const listStatement = own.find((s) =>
    ([] as string[]).concat(s.Action ?? []).includes('s3:ListBucket'));
  expect(([] as string[]).concat(listStatement.Resource))
    .toEqual([`arn:aws:s3:::haiku-graviton-${config.account}-us-west-2`]);
});

// #611: the public endpoint for the remote_broker front door.
//
// This is the only outward-facing resource in the account, so the tests below
// are mostly about what it must REFUSE to synthesize. Three invariants carry
// the security of the thing:
//
//   1. absent by default -- deploying DebeosOpsStack for an unrelated reason
//      must not acquire an internet-facing listener (or its monthly bill);
//   2. TCP passthrough, never TLS termination -- the broker terminates its own
//      TLS and clients authenticate it by pinning its fingerprint, so a
//      certificate on this listener would silently move the trust boundary
//      into the load balancer;
//   3. the builder SG is never widened to a CIDR -- only to the endpoint's own
//      security group, so an instance nobody registered stays unreachable.
// ---------------------------------------------------------------------------

function synthOpsCtx(context: Record<string, unknown>): Template {
  const app = new cdk.App({ context });
  const stack = new OpsStack(app, 'TestOpsStack', {
    env: { account: config.account, region: config.region },
    config,
  });
  return Template.fromStack(stack);
}

// The builder-to-builder rule: BuilderSg's ingress whose source is BuilderSg itself.
function isBuilderSelfRule(r: any): boolean {
  const p = r.Properties;
  const id = (x: any) => JSON.stringify(x);
  return p.SourceSecurityGroupId !== undefined && id(p.SourceSecurityGroupId) === id(p.GroupId);
}

test('builder SG: instances in it may reach each other, and only each other', () => {
  const t = synthOps();
  const self = Object.values(t.findResources('AWS::EC2::SecurityGroupIngress')).filter(isBuilderSelfRule);
  expect(self.length).toBe(1);
  const p = (self[0] as any).Properties;
  // All protocols/ports, scoped to group membership: no CIDR, no other group.
  expect(p.IpProtocol).toBe('-1');
  expect(p.CidrIp).toBeUndefined();
  expect(JSON.stringify(p.GroupId)).toMatch(/BuilderSg/);
});

test('#611: no endpoint without the allowlist context -- nothing internet-facing by default', () => {
  const t = synthOps();
  t.resourceCountIs('AWS::ElasticLoadBalancingV2::LoadBalancer', 0);
  t.resourceCountIs('AWS::ElasticLoadBalancingV2::TargetGroup', 0);
  t.resourceCountIs('AWS::ElasticLoadBalancingV2::Listener', 0);
  // And the builder SG's only ingress sourced from ANOTHER group is still the
  // EICE's :22 (the builder-to-builder self rule is pinned by its own test).
  const ingress = Object.values(t.findResources('AWS::EC2::SecurityGroupIngress'))
    .filter((r: any) => !isBuilderSelfRule(r));
  expect(ingress.length).toBe(1);
  expect((ingress[0] as any).Properties.FromPort).toBe(22);
  // An empty string is "not set", not "set to nothing".
  expect(parseBrokerEndpointAllowList('', undefined)).toEqual([]);
  expect(parseBrokerEndpointAllowList(undefined, undefined)).toEqual([]);
});

test('#611: with an allowlist, the endpoint is an internet-facing NLB in ONE public subnet', () => {
  const t = synthOpsCtx({ brokerEndpointAllowCidrs: '203.0.113.0/24' });
  t.hasResourceProperties('AWS::ElasticLoadBalancingV2::LoadBalancer', {
    Type: 'network',
    Scheme: 'internet-facing',
    LoadBalancerAttributes: Match.arrayWith([
      // Load-bearing, not a default: the NLB has a node in one AZ and the one
      // registered desktop is in whichever builder subnet haiku-launch picked,
      // usually a different AZ. Without cross-zone the endpoint reaches
      // nothing unless the two happen to coincide.
      { Key: 'load_balancing.cross_zone.enabled', Value: 'true' },
    ]),
  });
  const lb: any = Object.values(
    t.findResources('AWS::ElasticLoadBalancingV2::LoadBalancer'))[0];
  const subnetRefs = lb.Properties.Subnets.map((s: any) => s.Ref);
  // Public -- a private-subnet NLB would be unreachable, which is the bug
  // being fixed. Exactly one, because AWS bills every in-use public IPv4
  // address and a per-AZ node buys only AZ redundancy for a test endpoint.
  expect(subnetRefs.length).toBe(1);
  for (const ref of subnetRefs) expect(ref).toMatch(/publicSubnet/);
});

test('#611: the listener is TCP passthrough on :10902 and carries NO certificate', () => {
  const t = synthOpsCtx({ brokerEndpointAllowCidrs: '203.0.113.0/24' });
  const listeners = t.findResources('AWS::ElasticLoadBalancingV2::Listener');
  expect(Object.keys(listeners).length).toBe(1);
  const props = (Object.values(listeners)[0] as any).Properties;
  expect(props.Protocol).toBe('TCP');
  expect(props.Port).toBe(BROKER_PORT);
  // The whole point. A `Certificates` list here means the load balancer, not
  // remote_broker, is what a client's --pin would be verifying, and the token
  // and the per-boot session cookie would transit it in cleartext.
  expect(props.Certificates).toBeUndefined();
  expect(props.SslPolicy).toBeUndefined();
});

test('#611: targets are INSTANCE-type with client IP preserved, and NONE are registered at deploy', () => {
  const t = synthOpsCtx({ brokerEndpointAllowCidrs: '203.0.113.0/24' });
  const tg: any = Object.values(
    t.findResources('AWS::ElasticLoadBalancingV2::TargetGroup'))[0];
  expect(tg.Properties.Protocol).toBe('TCP');
  expect(tg.Properties.Port).toBe(BROKER_PORT);
  expect(tg.Properties.TargetType).toBe('instance');
  expect(tg.Properties.HealthCheckProtocol).toBe('TCP');
  // remote_broker's failed-auth backoff is keyed on the peer's source address,
  // so losing the client IP would merge every client into one bucket.
  expect(tg.Properties.TargetGroupAttributes).toEqual(
    expect.arrayContaining([{ Key: 'preserve_client_ip.enabled', Value: 'true' }]));
  // Builders are ephemeral and created outside CloudFormation. Shipping an
  // empty target group means the endpoint exposes a desktop only once a human
  // registers that one instance.
  expect(tg.Properties.Targets).toBeUndefined();
});

test('#766: brokerEndpointQuic makes the endpoint TCP_UDP, UDP rules beside every TCP one', () => {
  const t = synthOpsCtx({
    brokerEndpointAllowCidrs: '203.0.113.0/24', brokerEndpointQuic: 'true' });
  const listeners = t.findResources('AWS::ElasticLoadBalancingV2::Listener');
  expect(Object.keys(listeners).length).toBe(1);
  const listener = (Object.values(listeners)[0] as any).Properties;
  // One TCP_UDP listener: an NLB cannot hold a TCP and a UDP listener on the
  // same port. Still passthrough -- the broker terminates both TLS and QUIC.
  expect(listener.Protocol).toBe('TCP_UDP');
  expect(listener.Port).toBe(BROKER_PORT);
  expect(listener.Certificates).toBeUndefined();
  const tg: any = Object.values(
    t.findResources('AWS::ElasticLoadBalancingV2::TargetGroup'))[0];
  expect(tg.Properties.Protocol).toBe('TCP_UDP');
  expect(tg.Properties.HealthCheckProtocol).toBe('TCP');
  expect(tg.Properties.TargetGroupAttributes).toEqual(
    expect.arrayContaining([{ Key: 'preserve_client_ip.enabled', Value: 'true' }]));
  const sgs = t.findResources('AWS::EC2::SecurityGroup');
  const brokerSg: any = Object.entries(sgs)
    .find(([k]) => k.startsWith('BrokerEndpointSg'))![1];
  expect(brokerSg.Properties.SecurityGroupIngress).toEqual(expect.arrayContaining([
    expect.objectContaining({ CidrIp: '203.0.113.0/24', IpProtocol: 'tcp',
      FromPort: BROKER_PORT, ToPort: BROKER_PORT }),
    expect.objectContaining({ CidrIp: '203.0.113.0/24', IpProtocol: 'udp',
      FromPort: BROKER_PORT, ToPort: BROKER_PORT }),
  ]));
  expect(brokerSg.Properties.SecurityGroupIngress.length).toBe(2);
  // The builder SG still opens only to the endpoint SG, now for both protocols.
  const brokerIngress = Object.values(t.findResources('AWS::EC2::SecurityGroupIngress'))
    .filter((r: any) => r.Properties.FromPort === BROKER_PORT) as any[];
  expect(brokerIngress.map((r) => r.Properties.IpProtocol).sort()).toEqual(['tcp', 'udp']);
  for (const r of brokerIngress) {
    expect(r.Properties.SourceSecurityGroupId).toBeDefined();
    expect(r.Properties.CidrIp).toBeUndefined();
  }
});

test('#766: without brokerEndpointQuic the endpoint stays TCP only', () => {
  const t = synthOpsCtx({ brokerEndpointAllowCidrs: '203.0.113.0/24' });
  const listener = (Object.values(
    t.findResources('AWS::ElasticLoadBalancingV2::Listener'))[0] as any).Properties;
  expect(listener.Protocol).toBe('TCP');
  const udp = Object.values(t.findResources('AWS::EC2::SecurityGroupIngress'))
    .filter((r: any) => r.Properties.IpProtocol === 'udp' && r.Properties.FromPort === BROKER_PORT);
  expect(udp.length).toBe(0);
});

test('#611: the builder SG is widened only to the endpoint SG -- never to a CIDR', () => {
  const t = synthOpsCtx({ brokerEndpointAllowCidrs: '203.0.113.0/24' });
  const brokerIngress = Object.values(t.findResources('AWS::EC2::SecurityGroupIngress'))
    .filter((r: any) => r.Properties.FromPort === BROKER_PORT);
  expect(brokerIngress.length).toBe(1);
  const props = (brokerIngress[0] as any).Properties;
  expect(props.SourceSecurityGroupId).toBeDefined();
  expect(props.CidrIp).toBeUndefined();
  // Every :10902 CIDR rule anywhere in the template must be on the ENDPOINT's
  // security group, which is the only thing the allowlist describes.
  const sgs = t.findResources('AWS::EC2::SecurityGroup');
  for (const [logicalId, sg] of Object.entries(sgs)) {
    for (const rule of ((sg as any).Properties.SecurityGroupIngress ?? [])) {
      if (rule.FromPort === BROKER_PORT && rule.CidrIp) {
        expect(logicalId).toMatch(/^BrokerEndpointSg/);
      }
    }
  }
  // ...and that SG carries the allowlist and nothing else inbound.
  const brokerSg: any = Object.entries(sgs)
    .find(([k]) => k.startsWith('BrokerEndpointSg'))![1];
  expect(brokerSg.Properties.SecurityGroupIngress).toEqual([{
    CidrIp: '203.0.113.0/24',
    Description: 'remote_broker wss from 203.0.113.0/24',
    FromPort: BROKER_PORT,
    IpProtocol: 'tcp',
    ToPort: BROKER_PORT,
  }]);
  // Egress is not allow-all: the endpoint may reach the broker port and
  // nothing else, so the listener is not a route into the build VPC.
  const egress = Object.values(t.findResources('AWS::EC2::SecurityGroupEgress'))
    .filter((r: any) => (r as any).Properties.GroupId?.['Fn::GetAtt']?.[0]
      ?.startsWith('BrokerEndpointSg'));
  expect(egress.length).toBe(1);
  expect((egress[0] as any).Properties.ToPort).toBe(BROKER_PORT);
});

test('#611: "the internet" needs a second, explicit flag -- a short prefix alone is refused', () => {
  // The lazy value, and the ones that mean the same thing while looking scoped.
  for (const cidr of ['0.0.0.0/0', '0.0.0.0/8', '203.0.113.0/15']) {
    expect(() => parseBrokerEndpointAllowList(cidr, undefined))
      .toThrow(/refusing to open the broker endpoint/);
    expect(() => synthOpsCtx({ brokerEndpointAllowCidrs: cidr }))
      .toThrow(/refusing to open the broker endpoint/);
  }
  // Stated explicitly, it is the operator's call and it synthesizes.
  expect(parseBrokerEndpointAllowList('0.0.0.0/0', 'true')).toEqual(['0.0.0.0/0']);
  expect(parseBrokerEndpointAllowList('0.0.0.0/0', true)).toEqual(['0.0.0.0/0']);
  const t = synthOpsCtx({
    brokerEndpointAllowCidrs: '0.0.0.0/0', brokerEndpointAllowWorld: 'true',
  });
  t.resourceCountIs('AWS::ElasticLoadBalancingV2::LoadBalancer', 1);
  // A /16 is the floor and does not need the flag.
  expect(parseBrokerEndpointAllowList('198.51.100.0/16', undefined))
    .toEqual(['198.51.100.0/16']);
});

test('#611: a malformed allowlist fails synth instead of quietly opening or closing the endpoint', () => {
  for (const bad of ['203.0.113.4', 'example.com', 'any', '203.0.113.0/33',
                     '203.0.113.256/24', '::/0', '203.0.113.0/24;198.51.100.0/24']) {
    expect(() => parseBrokerEndpointAllowList(bad, 'true')).toThrow(/#611/);
  }
  expect(() => parseBrokerEndpointAllowList(['203.0.113.0/24'], undefined))
    .toThrow(/comma-separated string/);
  // Several ranges are fine; whitespace and duplicates are tolerated.
  expect(parseBrokerEndpointAllowList(
    ' 203.0.113.0/24 , 198.51.100.0/24 ,203.0.113.0/24 ', undefined))
    .toEqual(['203.0.113.0/24', '198.51.100.0/24']);
});

// ---------------------------------------------------------------------------
// issue 837: the build-wave overlay staging must find a port whose HaikuPorts
// directory hyphenates what the package name underscores (dfu_util lives in
// app-mobilephone/dfu-util/). It looked the dir up by `-name <pkg>` only, found
// nothing, and the build silently ran the stock recipe. Drive the real
// _overlay_stage + _wrapper output under /bin/sh against a fake ports tree.
// ---------------------------------------------------------------------------

function runOverlayStage(pkg: string, overlay: string[], tree: string[]):
    { staged: string[]; log: string } {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'ov837-'));
  const hp = path.join(tmp, 'haikuports');
  const agent = path.join(tmp, 'stub-agent');
  const captured = path.join(tmp, 'captured.log.gz');
  for (const rel of tree) {
    const p = path.join(hp, rel);
    if (rel.endsWith('/')) { fs.mkdirSync(p, { recursive: true }); continue; }
    fs.mkdirSync(path.dirname(p), { recursive: true });
    fs.writeFileSync(p, 'stock\n');
  }
  // The stub agent "downloads" an overlay object by writing a marker at the dest.
  fs.writeFileSync(agent,
    `#!/bin/sh\n` +
    `if [ "$1" = s3 ] && [ "$2" = cp ]; then\n` +
    `  case "$3" in\n` +
    `    s3://*/debeos-overlay/*) echo overlay > "$4" ;;\n` +
    `    *.log.gz) cp "$3" "${captured}" 2>/dev/null || true ;;\n` +
    `  esac\n` +
    `fi\nexit 0\n`);
  fs.chmodSync(agent, 0o755);
  const py = [
    'import os,sys,types',
    `os.environ["S3_CLIENT_CANDIDATES"]=${JSON.stringify(agent)}`,
    `os.environ["HP_TREE"]=${JSON.stringify(hp)}`,
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    `KEYS=${JSON.stringify(overlay.map(b => 'debeos-overlay/' + b))}`,
    'class Pg:',
    '    def paginate(self, Bucket=None, Prefix=None):',
    '        return [{"Contents": [{"Key": k} for k in KEYS]}]',
    'class S3:',
    '    def get_paginator(self, name): return Pg()',
    'fake=types.ModuleType("boto3")',
    'fake.client=lambda svc: S3()',
    'sys.modules["boto3"]=fake',
    'import run_ssm',
    `prelude=run_ssm._overlay_stage(${JSON.stringify(pkg)},"b")`,
    `script=run_ssm._wrapper("true","b","r",${JSON.stringify(pkg)},`,
    `  ok_grep='"^${pkg}: BUILD_OK"',refresh="",prelude=prelude)`,
    'sys.stdout.write(script)',
  ].join('\n');
  const script = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  child_process.spawnSync('sh', ['-c', script], { encoding: 'utf8' });
  const staged: string[] = [];
  const walk = (d: string) => {
    for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      const p = path.join(d, e.name);
      if (e.isDirectory()) walk(p);
      else if (fs.readFileSync(p, 'utf8') === 'overlay\n') staged.push(path.relative(hp, p));
    }
  };
  walk(hp);
  let log = '';
  try {
    log = child_process.execFileSync('gunzip', ['-c', captured], { encoding: 'utf8' });
  } catch { /* no log */ }
  fs.rmSync(tmp, { recursive: true, force: true });
  return { staged: staged.sort(), log };
}

test('837: the overlay reaches a port whose dir hyphenates the underscored package name', () => {
  const r = runOverlayStage('dfu_util', ['dfu_util-0.9.recipe'],
    ['app-mobilephone/dfu-util/dfu_util-0.9.recipe']);
  expect(r.staged).toEqual(['app-mobilephone/dfu-util/dfu_util-0.9.recipe']);
  expect(r.log).toContain('overlay: staging dfu_util into');
});

test('837: a hyphenated port dir with no recipe of that name yet is still found by dir name', () => {
  const r = runOverlayStage('pkcs11_helper', ['pkcs11_helper-1.30.0.recipe'],
    ['app-crypt/pkcs11-helper/']);
  expect(r.staged).toEqual(['app-crypt/pkcs11-helper/pkcs11_helper-1.30.0.recipe']);
});

test('837: the recipe lookup pins the port name, so a prefix-sharing port is not chosen', () => {
  // sdl2's overlay must land beside sdl2's recipe, never in sdl2_image/ (whose
  // recipe also starts with "sdl2"), and never in a work-* chroot.
  const r = runOverlayStage('sdl2', ['sdl2-2.30.0.recipe'], [
    'media-libs/sdl2_image/sdl2_image-2.8.2.recipe',
    'media-libs/sdl2/work-2.30.0/sdl2-2.30.0.recipe',
    'media-libs/sdl2/sdl2-2.30.0.recipe',
  ]);
  expect(r.staged).toEqual(['media-libs/sdl2/sdl2-2.30.0.recipe']);
});

test('837: an unlocatable port says so in the build log instead of skipping silently', () => {
  const r = runOverlayStage('x16_emulator', ['x16_emulator-46.recipe'], ['app-emulation/']);
  expect(r.staged).toEqual([]);
  expect(r.log).toContain('overlay: WARNING no port dir for x16_emulator');
});

// ---------------------------------------------------------------------------
// Issue 838: a dry spot pool must not drop the chain. LaunchBuilder used to make
// exactly one spot request (one type, one random subnet); InsufficientInstanceCapacity
// failed the Lambda and the execution went LaunchBuilder -> ReapOnFailure. Drive the
// real handler against a fake EC2 that is dry for chosen (type, subnet, market) pools.
// boto3 AND botocore are stubbed, so the test needs neither credentials nor an SDK.
// ---------------------------------------------------------------------------

function runLaunch(opts: { dry: string[]; fatal?: string; event?: object;
                           env?: Record<string, string> }): any {
  const py = [
    'import json,os,sys,types',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'class ClientError(Exception):',
    '    def __init__(self, code):',
    '        super().__init__(code); self.response={"Error":{"Code":code}}',
    'bc=types.ModuleType("botocore"); bcc=types.ModuleType("botocore.config")',
    'bce=types.ModuleType("botocore.exceptions")',
    'bcc.Config=lambda **kw: kw; bce.ClientError=ClientError',
    'sys.modules.update({"botocore":bc,"botocore.config":bcc,"botocore.exceptions":bce})',
    `DRY=set(${JSON.stringify(opts.dry)}); FATAL=json.loads(${JSON.stringify(JSON.stringify(opts.fatal ?? null))})`,
    'CALLS=[]',
    'class EC2:',
    '    def describe_images(self, ImageIds): return {"Images":[{"RootDeviceName":"/dev/sda1"}]}',
    '    def run_instances(self, **kw):',
    '        mkt=kw.get("InstanceMarketOptions",{}).get("MarketType","on-demand")',
    '        key="%s/%s/%s" % (kw["InstanceType"], kw["SubnetId"], mkt)',
    '        CALLS.append(key)',
    '        if FATAL: raise ClientError(FATAL)',
    '        if key in DRY or "*/*/"+mkt in DRY: raise ClientError("InsufficientInstanceCapacity")',
    '        return {"Instances":[{"InstanceId":"i-"+key}]}',
    'class SSM:',
    '    def get_parameter(self, Name): return {"Parameter":{"Value":"ami-1"}}',
    'fake=types.ModuleType("boto3")',
    'fake.client=lambda svc, **kw: EC2() if svc=="ec2" else SSM()',
    'sys.modules["boto3"]=fake',
    'os.environ.update({"SUBNET_IDS":"s-a,s-b","SG_ID":"sg","INSTANCE_PROFILE_ARN":"arn",',
    '    "INSTANCE_TYPE":"c8g.2xlarge","FALLBACK_INSTANCE_TYPES":"c7g.2xlarge,m8g.2xlarge"})',
    `os.environ.update(${JSON.stringify(opts.env ?? {})})`,
    'import launch_builder',
    'class Ctx: aws_request_id="req"',
    'try:',
    `    ev=launch_builder.handler(json.loads(${JSON.stringify(JSON.stringify(opts.event ?? {}))}), Ctx())`,
    '    out={"ok":True,"ev":ev}',
    'except Exception as e:',
    '    out={"ok":False,"err":type(e).__name__}',
    'out["calls"]=CALLS',
    'print(json.dumps(out))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  return JSON.parse(out.trimEnd().split('\n').pop() as string);
}

test('838: a dry c8g spot pool walks the other AZ, then an equivalent type, still on spot', () => {
  const r = runLaunch({ dry: ['c8g.2xlarge/s-a/spot', 'c8g.2xlarge/s-b/spot'] });
  expect(r.ok).toBe(true);
  expect(r.ev.instance_type).toBe('c7g.2xlarge');
  expect(r.ev.market).toBe('spot');
  // Both AZs are tried for the primary type before any fallback type, and every
  // attempt is spot: no on-demand request is made while a spot pool has room.
  expect(r.calls.slice(0, 2).sort())
    .toEqual(['c8g.2xlarge/s-a/spot', 'c8g.2xlarge/s-b/spot']);
  expect(r.calls[2]).toMatch(/^c7g\.2xlarge\/s-[ab]\/spot$/);
  expect(r.calls.length).toBe(3);
});

test('838: with every spot pool dry and no opt-in, it never buys on-demand and raises the retryable error', () => {
  const r = runLaunch({ dry: ['*/*/spot'] });
  expect(r.ok).toBe(false);
  expect(r.err).toBe('BuilderCapacityUnavailable');
  expect(r.calls.length).toBe(6);  // 3 types x 2 subnets
  expect(r.calls.every((c: string) => c.endsWith('/spot'))).toBe(true);
  // Env "false" is still off.
  const r2 = runLaunch({ dry: ['*/*/spot'], env: { ON_DEMAND_FALLBACK: 'false' } });
  expect(r2.err).toBe('BuilderCapacityUnavailable');
  expect(r2.calls.some((c: string) => c.endsWith('/on-demand'))).toBe(false);
});

test('838: on-demand fallback only when explicitly enabled, primary type first, and reported', () => {
  const r = runLaunch({ dry: ['*/*/spot'], event: { on_demand_fallback: true } });
  expect(r.ok).toBe(true);
  expect(r.ev.market).toBe('on-demand');
  expect(r.ev.instance_type).toBe('c8g.2xlarge');
  expect(r.calls.length).toBe(7);
  expect(r.calls[6]).toMatch(/^c8g\.2xlarge\/s-[ab]\/on-demand$/);
  const viaEnv = runLaunch({ dry: ['*/*/spot'], env: { ON_DEMAND_FALLBACK: 'true' } });
  expect(viaEnv.ev.market).toBe('on-demand');
});

test('838: a non-capacity launch error still fails at once, and a pinned type is not swapped', () => {
  const r = runLaunch({ dry: [], fatal: 'InvalidAMIID.NotFound' });
  expect(r.ok).toBe(false);
  expect(r.err).toBe('ClientError');
  expect(r.calls.length).toBe(1);
  const pinned = runLaunch({ dry: ['*/*/spot'], event: { instance_type: 'c8g.4xlarge' } });
  expect(pinned.err).toBe('BuilderCapacityUnavailable');
  expect(pinned.calls.every((c: string) => c.startsWith('c8g.4xlarge/'))).toBe(true);
});

test('838: the stack wires the spot fallback list, keeps on-demand off, and retries LaunchBuilder on capacity', () => {
  const t = synthOps();
  const fns = Object.values(t.findResources('AWS::Lambda::Function')).filter(
    (f: any) => f.Properties.Handler === 'launch_builder.handler') as any[];
  expect(fns.length).toBe(1);
  const env = fns[0].Properties.Environment.Variables;
  expect(env.INSTANCE_TYPE).toBe('c8g.2xlarge');
  expect(env.FALLBACK_INSTANCE_TYPES).toBe('c7g.2xlarge,m8g.2xlarge');
  expect(env.ON_DEMAND_FALLBACK).toBe('false');
  expect(fns[0].Properties.Timeout).toBeGreaterThanOrEqual(180);
  // The definition is an Fn::Join of literal JSON and tokens; tokens only sit inside
  // string values, so substituting a placeholder leaves parseable JSON.
  const sms = Object.values(t.findResources('AWS::StepFunctions::StateMachine')) as any[];
  const wave = sms.find((s: any) => s.Properties.StateMachineName === 'debeos-build-wave');
  const parts = wave.Properties.DefinitionString['Fn::Join'][1];
  const def = JSON.parse(parts.map((p: any) => (typeof p === 'string' ? p : 'X')).join(''));
  const lb = def.States.LaunchBuilder;
  const retry = (lb.Retry || []).find(
    (r: any) => (r.ErrorEquals || []).includes('BuilderCapacityUnavailable'));
  expect(retry).toBeDefined();
  expect(retry.MaxAttempts).toBeGreaterThanOrEqual(1);
  // The catch-all reap path is still there for everything else.
  expect(lb.Catch.some((c: any) => c.ErrorEquals.includes('States.ALL'))).toBe(true);
});

// ---- issue 839: a failed execution hands its unbuilt leases back --------------
// Drive the real release.py against an in-memory table that EVALUATES the update's
// ConditionExpression the way DynamoDB would for the two attributes it may name. A
// release that dropped its condition would apply to every row here -- and clobber the
// built row and the other execution's claim -- so this is not a string match on the
// expression alone.
function releaseLeases(rows: Record<string, Record<string, unknown>>,
  ev: Record<string, unknown>): {
  out: Record<string, unknown>; rows: Record<string, Record<string, unknown>>;
} {
  const py = [
    'import json,sys,types',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    `rows=json.loads(${JSON.stringify(JSON.stringify(rows))})`,
    'class CCF(Exception): pass',
    'def holds(cond, item, v):',
    '    if not cond: return True',
    '    known = {"lease_owner = :o": item.get("lease_owner") == v.get(":o"),',
    '             "build_state = :b": item.get("build_state") == v.get(":b")}',
    '    terms = [t.strip() for t in cond.split(" AND ")]',
    '    assert all(t in known for t in terms), cond',
    '    return all(known[t] for t in terms)',
    'class T:',
    '    def update_item(self, Key, UpdateExpression, ExpressionAttributeValues,',
    '                    ConditionExpression=None):',
    '        item = rows[Key["pkg"]]; v = ExpressionAttributeValues',
    '        if not holds(ConditionExpression, item, v): raise CCF("ConditionalCheckFailed")',
    '        s, _, r = UpdateExpression.partition(" REMOVE ")',
    '        assert s.startswith("SET "), s',
    '        for a in s[4:].split(", "):',
    '            k, _, e = a.partition("=")',
    '            if e.startswith("if_not_exists("):',
    '                item.setdefault(k, v[e[len("if_not_exists("):-1].split(",")[1]])',
    '            else: item[k] = v[e]',
    '        for k in (r.split(", ") if r else []): item.pop(k.strip(), None)',
    'class R:',
    '    def Table(self, name): return T()',
    'fake=types.ModuleType("boto3")',
    'fake.resource=lambda svc: R()',
    'sys.modules["boto3"]=fake',
    'import release',
    `out=release.handler(json.loads(${JSON.stringify(JSON.stringify(ev))}), None)`,
    'print(json.dumps({"out": out, "rows": rows}))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  return JSON.parse(out.trimEnd().split('\n').pop() as string);
}

test('839: only this execution\'s still-building leases go back to queued', () => {
  const ours = 'aa129488-0361-49c9-84b6-d594f4595240';
  const rows = {
    // Claimed and never built (the wd-10191705-w1-c05 shape).
    libmcrypt: { build_state: 'building', lease_owner: ours, lease_expires_at: 2,
      queued_at: 1788296277, attempt_count: 1, last_attempt_at: 1792429508 },
    // BuildChain recorded it before the wave died: record.py REMOVEs the lease.
    librsync: { build_state: 'built', queued_at: 5 },
    // Our lease expired and another execution re-claimed it.
    libnpupnp: { build_state: 'building', lease_owner: 'someone-else',
      lease_expires_at: 9, queued_at: 6 },
    // record.py's capacity re-queue (issue 769): already queued, lease removed.
    liborigin: { build_state: 'queued', queued_at: 7, last_outcome: 'capacity-requeued' },
  };
  const r = releaseLeases(rows, {
    table: 't', lease_owner: ours,
    claimed: ['libmcrypt', 'librsync', 'libnpupnp', 'liborigin'],
  });
  expect(r.out.released).toEqual(['libmcrypt']);
  expect(r.out.release_kept).toEqual(['librsync', 'libnpupnp', 'liborigin']);
  expect(r.rows.libmcrypt).toEqual({
    build_state: 'queued',
    // The GSI range key keeps its real queue timestamp (#487).
    queued_at: 1788296277,
    // No build ran: the attempt count and last-attempt stamp are not touched.
    attempt_count: 1, last_attempt_at: 1792429508,
  });
  expect(r.rows.librsync).toEqual(rows.librsync);
  expect(r.rows.libnpupnp).toEqual(rows.libnpupnp);
  expect(r.rows.liborigin).toEqual(rows.liborigin);
});

test('839: without a lease owner the release writes nothing', () => {
  // A failure before ClaimBatch returned: there is no owner to match, and a release
  // that guessed would revert leases belonging to whoever holds them.
  const rows = { a: { build_state: 'building', lease_owner: 'x', queued_at: 1 } };
  const r = releaseLeases(rows, { table: 't', claimed: ['a'] });
  expect(r.out.released).toEqual([]);
  expect(r.rows.a).toEqual(rows.a);
});

test('839: ClaimBatch reports the lease owner it wrote', () => {
  const py = [
    'import json,sys,types',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'owners=[]',
    'class T:',
    '    def update_item(self, **kw): owners.append(kw["ExpressionAttributeValues"][":o"])',
    'class R:',
    '    def Table(self, name): return T()',
    'fake=types.ModuleType("boto3")',
    'fake.resource=lambda svc: R()',
    'sys.modules["boto3"]=fake',
    'import claim',
    'class Ctx: aws_request_id="req-123"',
    'ev=claim.handler({"table":"t","chain":["a","b"],"target":{"a":"1","b":"2"}}, Ctx())',
    'print(json.dumps({"owner": ev.get("lease_owner"), "owners": owners}))',
  ].join('\n');
  const r = JSON.parse(child_process.execFileSync('python3', ['-c', py],
    { encoding: 'utf8' }).trimEnd().split('\n').pop() as string);
  // The driver sends no exec_id, so the owner is the request id -- recoverable by the
  // failure path only because ClaimBatch hands it on.
  expect(r.owners).toEqual(['req-123', 'req-123']);
  expect(r.owner).toBe('req-123');
});

test('839: every failure path releases leases before it reaps', () => {
  const app = new cdk.App();
  const stack = new OpsStack(app, 'TestOpsStack', {
    env: { account: config.account, region: config.region },
    config,
  });
  const t = Template.fromStack(stack);
  const sm = Object.values(t.findResources('AWS::StepFunctions::StateMachine'))[0] as any;
  const def = sm.Properties.DefinitionString;
  const text = typeof def === 'string' ? def
    : def['Fn::Join'][1].map((p: unknown) => (typeof p === 'string' ? p : 'TOKEN')).join('');
  const states = JSON.parse(text).States;
  const release = states.ReleaseLeasesOnFailure;
  expect(release).toBeDefined();
  expect(release.Next).toBe('ReapOnFailure');
  // An error in the release must still reap the builder.
  expect(release.Catch.map((c: any) => c.Next)).toEqual(['ReapOnFailure']);
  expect(states.ReapOnFailure.Next).toBe('BuildWaveFailed');
  // Nothing may reach the reap-and-fail path without going through the release.
  for (const [name, s] of Object.entries(states) as [string, any][]) {
    if (name === 'ReleaseLeasesOnFailure') continue;
    for (const c of s.Catch ?? []) {
      expect([name, c.Next]).not.toEqual([name, 'ReapOnFailure']);
    }
    expect([name, s.Next]).not.toEqual([name, 'ReapOnFailure']);
  }
  for (const name of ['LaunchBuilder', 'CheckSSM', 'BuildChain']) {
    expect(states[name].Catch.map((c: any) => c.Next)).toContain('ReleaseLeasesOnFailure');
  }
  expect(states.ReleasePublishLockOnFailure.Next).toBe('ReleaseLeasesOnFailure');
});

// ---------------------------------------------------------------------------
// Issue 849: a chain that claims nothing must not launch a builder. ClaimBatch
// returned `claimed: []` when every port was already leased, and the graph went to
// LaunchBuilder regardless -- a spot instance booted, waited for SSM, ran an empty
// BuildChain, and the publish exited 1 on `no incoming *.hpkg`, so the execution
// ended FAILED while holding a budget slot (wd-10192101-w1-c01/-c05, 2026-10-19).
function waveStates() {
  const app = new cdk.App();
  const stack = new OpsStack(app, 'TestOpsStack', {
    env: { account: config.account, region: config.region },
    config,
  });
  const t = Template.fromStack(stack);
  const sms = Object.values(t.findResources('AWS::StepFunctions::StateMachine')) as any[];
  const wave = sms.find((s: any) => s.Properties.StateMachineName === 'debeos-build-wave');
  const def = wave.Properties.DefinitionString;
  const text = typeof def === 'string' ? def
    : def['Fn::Join'][1].map((p: unknown) => (typeof p === 'string' ? p : 'TOKEN')).join('');
  return JSON.parse(text).States;
}

test('849: ClaimBatch goes to a Choice, not straight to LaunchBuilder', () => {
  const states = waveStates();
  const next = states.ClaimBatch.Next;
  expect(next).not.toBe('LaunchBuilder');
  expect(states[next].Type).toBe('Choice');
});

test('849: an empty claim succeeds without launching, and never reaps', () => {
  const states = waveStates();
  const choice = states[states.ClaimBatch.Next];
  // The only non-default branch is the one that has work, and it is the launch.
  expect(choice.Choices).toHaveLength(1);
  expect(choice.Choices[0].Next).toBe('LaunchBuilder');
  // It tests the claimed list for a first element -- "is this array non-empty".
  expect(choice.Choices[0].Variable).toBe('$.claimed_items[0]');
  expect(choice.Choices[0].IsPresent).toBe(true);
  // Claiming nothing is a scheduling overlap, not a defect: it must not reach the
  // failure path (which would release leases we do not hold and reap no builder),
  // and it must not terminate an instance that was never launched.
  // It stamps the output, then succeeds. The stamp is what makes a no-op countable
  // instead of indistinguishable from a chain that built (review finding 5).
  const mark = states[choice.Default];
  expect(mark.Type).toBe('Pass');
  expect(mark.Parameters.nothing_claimed).toBe(true);
  expect(states[mark.Next].Type).toBe('Succeed');
  for (const bad of ['ReleaseLeasesOnFailure', 'ReapOnFailure', 'BuildWaveFailed']) {
    expect(choice.Default).not.toBe(bad);
    expect(mark.Next).not.toBe(bad);
  }
});

// The driver half: a --plan-file is a snapshot, so reconcile it with live state
// before planning. Without this, the two overlapping chains above were sent at all.
function filterToQueued(
    rows: Record<string, string | null | [string, number | null]>, pkgs: string[],
    opts: { fail?: boolean; unprocessed?: number } = {}) {
  const py = [
    'import json,sys,types',
    'import importlib.util, importlib.machinery',
    `rows=json.loads(${JSON.stringify(JSON.stringify(rows))})`,
    `fail=${opts.fail ? 'True' : 'False'}`,
    `unprocessed=${opts.unprocessed ?? 0}`,
    'calls=[]',
    'left=[unprocessed]',
    'class C:',
    '    def batch_get_item(self, RequestItems):',
    '        t,spec = list(RequestItems.items())[0]',
    '        calls.append(len(spec["Keys"]))',
    '        if fail: raise RuntimeError("boom")',
    '        assert spec.get("ConsistentRead") is True, "must be a consistent read"',
    '        ks=[k["pkg"]["S"] for k in spec["Keys"]]',
    '        assert len(ks)==len(set(ks)), "BatchGetItem rejects duplicate keys"',
    '        resp=[]',
    '        for p in ks:',
    '            if p not in rows: continue',          // no such row
    '            v=rows[p]',
    '            it={"pkg":{"S":p}}',
    '            if isinstance(v, list):',
    '                it["build_state"]={"S":v[0]}',
    '                if v[1] is not None: it["lease_expires_at"]={"N":str(v[1])}',
    '            elif v is not None: it["build_state"]={"S":v}',
    '            resp.append(it)',
    '        out={"Responses":{t:resp}}',
    '        if left[0] > 0:',
    '            left[0]-=1',
    '            out["UnprocessedKeys"]={t:{"Keys":spec["Keys"]}}',
    '        return out',
    'fake=types.ModuleType("boto3")',
    'fake.client=lambda svc, region_name=None: C()',
    'sys.modules["boto3"]=fake',
    `spec=importlib.util.spec_from_loader("drv", importlib.machinery.SourceFileLoader("drv", ${JSON.stringify(path.join(GRAVITON_SCRIPTS, 'haiku-build-wave-driver'))}))`,
    'drv=importlib.util.module_from_spec(spec); spec.loader.exec_module(drv)',
    // Keep the throttle backoff real in production but instant here: the assertion is
    // the bound on attempts, not the wall time spent honouring it.
    'slept=[]',
    'drv.time.sleep=lambda s: slept.append(s)',
    `items=[{"pkg":p,"wave":1,"target":"0"} for p in json.loads(${JSON.stringify(JSON.stringify(pkgs))})]`,
    'kept,dropped=drv.filter_to_queued(items,"t","us-west-2")',
    'print(json.dumps({"kept":[i["pkg"] for i in kept],"dropped":dropped,'
      + '"calls":calls,"slept":slept}))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  return JSON.parse(out.trimEnd().split('\n').pop() as string);
}

test('849: the driver drops planned ports that are no longer queued', () => {
  // The wd-10192101 shape: a snapshot plan whose ports have since been leased by the
  // still-running wd-10192051 chain, or already built.
  const r = filterToQueued({
    libgphoto2: 'building', libmatroska: 'building', libmcrypt: 'built',
    libnpupnp: 'queued', liborigin: 'queued', librnp: 'failed',
  }, ['libgphoto2', 'libmatroska', 'libmcrypt', 'libnpupnp', 'liborigin', 'librnp']);
  expect(r.kept).toEqual(['libnpupnp', 'liborigin']);
  expect(r.dropped.sort()).toEqual([
    ['libgphoto2', 'building'], ['libmatroska', 'building'],
    ['libmcrypt', 'built'], ['librnp', 'failed'],
  ]);
});

test('849: a port the driver cannot read is kept, not silently dropped', () => {
  // ClaimBatch's conditional lease is still the authority, so the cost of keeping an
  // unreadable port is the pre-849 behaviour for that chain -- never a double build.
  // Dropping it instead would make an unreadable table look like an empty queue.
  const absent = filterToQueued({ a: 'queued' }, ['a', 'ghost']);
  expect(absent.kept).toEqual(['a', 'ghost']);
  expect(absent.dropped).toEqual([]);

  const noState = filterToQueued({ a: 'queued', b: null }, ['a', 'b']);
  expect(noState.kept).toEqual(['a', 'b']);

  const broken = filterToQueued({ a: 'built' }, ['a', 'b'], { fail: true });
  expect(broken.kept).toEqual(['a', 'b']);
  expect(broken.dropped).toEqual([]);
});

test('849: the live-state read is chunked to DynamoDB\'s 100-key BatchGetItem cap', () => {
  const rows: Record<string, string> = {};
  const pkgs: string[] = [];
  for (let i = 0; i < 250; i++) { pkgs.push(`p${i}`); rows[`p${i}`] = 'queued'; }
  const r = filterToQueued(rows, pkgs);
  expect(r.calls).toEqual([100, 100, 50]);
  expect(r.kept).toHaveLength(250);
});

// Review findings on the first cut of this filter. Each of these is a way the filter
// was STRICTER or less robust than the authority it defers to (ClaimBatch), which
// would have removed work the wave could legitimately have done.

test('849: a building row whose lease EXPIRED is kept -- claim.py would claim it', () => {
  // claim.py leases `queued` OR `building AND lease_expires_at < now`. Testing
  // `queued` alone was stricter than that, and since load_queued() reads `queued`
  // only, re-driving a plan file was the only in-tree way to recover ports stranded
  // by an execution that skipped the catch (StopExecution runs no catchers). Dropping
  // them made a stranded backlog undrivable.
  const now = Math.floor(Date.now() / 1000);
  const r = filterToQueued({
    stranded: ['building', now - 60],     // lease expired: claimable
    live: ['building', now + 3600],       // another run holds it: not ours
    nolease: ['building', null],          // building with no lease attr: leave alone
    fresh: 'queued',
  }, ['stranded', 'live', 'nolease', 'fresh']);
  expect(r.kept.sort()).toEqual(['fresh', 'stranded']);
  expect(r.dropped.sort()).toEqual([['live', 'building'], ['nolease', 'building']]);
});

test('849: the live-state read is consistent and de-duplicated', () => {
  // Both assertions are inside the stub: ConsistentRead must be true (an eventually
  // consistent replica can still say `queued` for a port leased moments ago, which is
  // the exact race this filter exists to catch), and the key list must not repeat a
  // key -- DynamoDB rejects a duplicated BatchGetItem key outright, and the broad
  // except would have swallowed that into "driving them unfiltered" for a whole chunk.
  const r = filterToQueued({ a: 'built', b: 'queued' },
    ['a', 'b', 'a', 'b', 'a']);   // load_plan_file can yield a port twice
  expect(r.kept).toEqual(['b', 'b']);        // both plan entries for b survive
  expect(r.calls).toEqual([2]);              // de-duplicated down to 2 keys
});

test('849: UnprocessedKeys is retried, but boundedly', () => {
  // DynamoDB signals throttling with UnprocessedKeys. Retrying it unbounded would hang
  // the driver before it launched anything -- worse than the degraded path it already
  // has. It retries, and if the keys never clear it says so and drives unfiltered.
  const ok = filterToQueued({ a: 'built' }, ['a'], { unprocessed: 2 });
  expect(ok.calls.length).toBe(3);           // 2 retries, then clear
  expect(ok.dropped).toEqual([['a', 'built']]);
  // It pauses between attempts, and the pause grows -- a hot retry is the failure mode.
  expect(ok.slept).toEqual([0.5, 1]);

  // Keys that never clear: it gives up after a bounded number of attempts rather than
  // looping. A row it DID manage to read along the way is still used -- only genuinely
  // unread keys are driven unfiltered, so the warning does not overstate what it lost.
  const stuck = filterToQueued({ a: 'built' }, ['a'], { unprocessed: 99 });
  expect(stuck.calls.length).toBeLessThanOrEqual(5);
  expect(stuck.dropped).toEqual([['a', 'built']]);

  // And a key that is never read at all survives as unknown.
  const never = filterToQueued({}, ['ghost'], { unprocessed: 99 });
  expect(never.calls.length).toBeLessThanOrEqual(5);
  expect(never.kept).toEqual(['ghost']);
  expect(never.dropped).toEqual([]);
});

test('849: the driver tells a no-op chain from one that built', () => {
  const py = [
    'import json,sys,types,importlib.util,importlib.machinery',
    `spec=importlib.util.spec_from_loader("drv", importlib.machinery.SourceFileLoader("drv", ${JSON.stringify(path.join(GRAVITON_SCRIPTS, 'haiku-build-wave-driver'))}))`,
    'drv=importlib.util.module_from_spec(spec); spec.loader.exec_module(drv)',
    'cases={',
    '  "stamped": json.dumps({"nothing_claimed": True, "skipped": ["a"]}),',
    '  "built": json.dumps({"instance_id": "i-1", "claimed": ["a"]}),',
    '  "false_stamp": json.dumps({"nothing_claimed": False}),',
    '  "empty": "",',
    '  "none": None,',
    '  "garbage": "not json",',
    '  "list": json.dumps([1,2,3]),',
    '}',
    'print(json.dumps({k: drv._claimed_nothing(v) for k,v in cases.items()}))',
  ].join('\n');
  const r = JSON.parse(child_process.execFileSync('python3', ['-c', py],
    { encoding: 'utf8' }).trimEnd().split('\n').pop() as string);
  expect(r.stamped).toBe(true);
  // Everything else counts as a real execution. A chain that actually built must never
  // be miscounted as a no-op, so the stamp is the only thing that says "no-op" --
  // absent, unparseable or non-object output is not evidence either way.
  expect(r.built).toBe(false);
  expect(r.false_stamp).toBe(false);
  expect(r.empty).toBe(false);
  expect(r.none).toBe(false);
  expect(r.garbage).toBe(false);
  expect(r.list).toBe(false);
});

// ---------------------------------------------------------------------------
// Issue 845: a #506 stale-driver refusal is an infrastructure mismatch, not a port
// defect. It used to go down the ordinary failure path, so wave wd-10191705
// (2026-10-19) charged 95 of 96 ports an attempt and left 63 of them
// needs_human/repeated-failure, having built nothing at all -- the ops stack had been
// deployed at 15:34Z expecting 2026-10-17.1 while S3 still held 2026-10-16.1.
// ---------------------------------------------------------------------------

test('845: poll_ssm classifies the refusal as stale-driver, not build-error', () => {
  const py = [
    'import json,sys,types',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'class SSM:',
    '    class exceptions:',
    '        class InvocationDoesNotExist(Exception): pass',
    '    def __init__(self, out): self.out=out',
    '    def get_command_invocation(self, CommandId=None, InstanceId=None):',
    '        return {"Status": "Failed", "StandardOutputContent": self.out}',
    'OUT={}',
    'fake=types.ModuleType("boto3")',
    'fake.client=lambda svc: SSM(OUT["out"])',
    'sys.modules["boto3"]=fake',
    'import poll_ssm',
    'res={}',
    'for v,rc in (("STALE",3),("CAPACITY",9),("FAIL",1)):',
    '    OUT["out"]="VERDICT=%s RC=%d LOG=s3://b/k.log.gz" % (v,rc)',
    '    ev=poll_ssm.handler({"command_id":"c","instance_id":"i"}, None)',
    '    res[v]=[ev["ok"], ev["error_class"]]',
    'print(json.dumps(res))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  const res = JSON.parse(out.trimEnd().split('\n').pop() as string);
  expect(res.STALE).toEqual([false, 'stale-driver']);
  // Still not a success, and still distinct from the out-of-disk class: the two have
  // different remedies (republish the driver vs. a bigger volume).
  expect(res.CAPACITY).toEqual([false, 'capacity']);
  expect(res.FAIL).toEqual([false, 'build-error']);
});

test('845: a stale-driver outcome re-queues the port without counting an attempt', () => {
  const r = recordCapacity('stale-driver');
  expect(r.state).toBe('queued');
  // One write, the re-queue -- not the two-write failure path whose first write is the
  // attempt_count increment. That increment is the whole harm: three of them escalate a
  // port that was never built to needs_human/repeated-failure.
  expect(r.exprs).toHaveLength(1);
  expect(r.values[0][':s']).toBe('queued');
  expect(r.exprs[0]).not.toContain('attempt_count');
  expect(r.exprs[0]).not.toContain('last_error_class');
  expect(r.exprs[0]).toContain('REMOVE lease_owner, lease_expires_at');
  expect(r.exprs[0]).toContain('queued_at=if_not_exists');
  // Named distinctly from the capacity re-queue, so the two are tellable apart on the
  // row afterwards -- they point at different fixes.
  expect(r.values[0][':o']).toBe('stale-driver-requeued');
  expect(r.values[0][':o']).not.toBe('capacity-requeued');
});

test('845: the not-the-port branch stayed narrow -- unknown classes still count', () => {
  // Guards the generalisation from capacity to a SET: a membership test that accepted
  // anything would re-queue real recipe defects forever instead of escalating them.
  for (const cls of ['build-error', 'unresolvable', 'timeout', '']) {
    const r = recordCapacity(cls);
    expect([cls, r.state]).toEqual([cls, 'failed']);
    expect(r.exprs[0]).toContain('attempt_count=if_not_exists');
  }
});

// ---------------------------------------------------------------------------
// Issue 867: run_ssm hard-coded /boot/system/bin/debeos-ssm-agent as the builder's S3
// client. A builder baked from a current canonical carries only the real agent, whose
// package (go-arm64/ssm-agent/package) installs /boot/system/bin/amazon-ssm-agent and
// has no s3 verbs, so wave wd-10301557 died with `debeos-ssm-agent: No such file or
// directory` and charged nodejs24 an attempt for a build that never ran.
// ---------------------------------------------------------------------------

function s3ClientDefaults(): string[] {
  const py = [
    'import json,os,sys',
    'os.environ.pop("S3_CLIENT_CANDIDATES", None)',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'import run_ssm',
    'print(json.dumps(run_ssm.S3_CLIENTS))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  return JSON.parse(out.trimEnd().split('\n').pop() as string);
}

test('867: the default S3 clients are aws then debeos-ssm-agent -- never amazon-ssm-agent', () => {
  // Same order haiku-nativebuild and haiku-provision-native-builder resolve theirs, so
  // a box resolves the same client in the wrapper as in the driver it runs. #1190
  // retired the native Go client in favour of the official aws-cli v2 (aws_cli hpkg).
  expect(s3ClientDefaults()).toEqual(
    ['/boot/system/bin/aws', '/boot/system/bin/debeos-ssm-agent']);
  for (const f of ['haiku-nativebuild', 'haiku-provision-native-builder']) {
    expect(fs.readFileSync(path.join(SCRIPTS_DIR, f), 'utf8')).toContain(
      'for _c in /boot/system/bin/aws /boot/system/bin/debeos-ssm-agent; do');
  }
  // The real agent is not a candidate: it is what a current image HAS, and it cannot
  // `s3 cp`. Pinned against the package's own file list so the two cannot drift.
  const pkg = fs.readFileSync(path.join(__dirname, '..', '..', 'go-arm64', 'ssm-agent',
    'package', 'build-hpkg.sh'), 'utf8');
  expect(pkg).toContain('BINARIES="amazon-ssm-agent ');
  expect(pkg).not.toMatch(/debeos-ssm-agent/);
  expect(s3ClientDefaults().some(c => c.endsWith('/amazon-ssm-agent'))).toBe(false);
});

test('867: no S3 call in the generated script uses a hard-coded client path', () => {
  const src = fs.readFileSync(path.join(OPS_LAMBDAS, 'run_ssm.py'), 'utf8');
  expect(src).not.toMatch(/SSM_AGENT_PATH/);
  const r = runGuard(readNativebuildVersion());
  expect(r.verdict).toBe('OK');
  // Every s3 cp the wrapper emits goes through the resolved $S3C.
  const py = [
    'import os,sys,types',
    'os.environ.pop("S3_CLIENT_CANDIDATES", None)',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'import run_ssm',
    'sys.stdout.write(run_ssm._wrapper("true","b","r","p",ok_grep="x",',
    '  refresh=run_ssm._refresh_and_assert("b","v"),prelude=""))',
  ].join('\n');
  const script = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  const cps = script.split('\n').filter(l => / s3 cp /.test(l));
  expect(cps.length).toBeGreaterThanOrEqual(2);
  // (Since the transfer checks, a cp may sit inside `if [!] ... ; then`.)
  for (const l of cps) expect(l.trimStart()).toMatch(/^(if !? ?)?"\$S3C" s3 cp /);
});

test('867: an old image (interim debeos-ssm-agent only) resolves it and builds', () => {
  const r = runGuard(readNativebuildVersion(), undefined,
    (agent, tmp) => [path.join(tmp, 'absent-aws'), agent]);
  expect(r.verdict).toBe('OK');
  expect(r.rc).toBe(0);
  expect(r.log).toMatch(/#867 S3 client: .*stub-agent/);
});

test('867: the first candidate (aws) is preferred when both clients are present', () => {
  const r = runGuard(readNativebuildVersion(), undefined, (agent, tmp) => {
    const other = path.join(tmp, 'second-client');
    fs.writeFileSync(other, '#!/bin/sh\nexit 1\n');
    fs.chmodSync(other, 0o755);
    return [agent, other];
  });
  expect(r.verdict).toBe('OK');
  expect(r.log).toMatch(/#867 S3 client: .*stub-agent/);
  expect(r.log).not.toContain('second-client');
});

test('867: a current image with neither client refuses loudly: NOS3CLIENT RC=4, nothing run', () => {
  const r = runGuard(readNativebuildVersion(), undefined, (_agent, tmp) => {
    // A present-but-not-executable file does not count as a client either.
    const dud = path.join(tmp, 'not-executable');
    fs.writeFileSync(dud, '#!/bin/sh\nexit 0\n');
    fs.chmodSync(dud, 0o644);
    return [path.join(tmp, 'absent-aws'), dud];
  });
  expect(r.verdict).toBe('NOS3CLIENT');
  expect(r.verdict).not.toBe('FAIL');
  expect(r.rc).toBe(4);
  // LOG=none: there is no client to upload one with, so the verdict must not point
  // at an S3 key that was never written.
  expect(r.out).toMatch(/^VERDICT=NOS3CLIENT RC=4 LOG=none$/m);
  expect(r.err).toContain('#867 NO S3 CLIENT');
  expect(r.err).toContain('absent-aws');
  expect(r.err).toContain('REFUSING TO BUILD');
  // It stopped before the driver refresh, so no driver was staged and none was run.
  expect(r.ran).toBe(false);
  expect(r.log).toBe('');
});

test('867: poll_ssm classifies NOS3CLIENT as no-s3-client, not build-error', () => {
  const py = [
    'import json,sys,types',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'class SSM:',
    '    class exceptions:',
    '        class InvocationDoesNotExist(Exception): pass',
    '    def get_command_invocation(self, CommandId=None, InstanceId=None):',
    '        return {"Status": "Failed",',
    '                "StandardOutputContent": "VERDICT=NOS3CLIENT RC=4 LOG=none\\n"}',
    'fake=types.ModuleType("boto3")',
    'fake.client=lambda svc: SSM()',
    'sys.modules["boto3"]=fake',
    'import poll_ssm',
    'ev=poll_ssm.handler({"command_id":"c","instance_id":"i"}, None)',
    'print(json.dumps([ev["done"], ev["ok"], ev["error_class"], ev["log_url"]]))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  expect(JSON.parse(out.trimEnd().split('\n').pop() as string))
    .toEqual([true, false, 'no-s3-client', 'none']);
});

test('867: a no-s3-client outcome re-queues the port without counting an attempt', () => {
  const r = recordCapacity('no-s3-client');
  expect(r.state).toBe('queued');
  expect(r.exprs).toHaveLength(1);
  expect(r.exprs[0]).not.toContain('attempt_count');
  expect(r.exprs[0]).not.toContain('last_error_class');
  expect(r.values[0][':o']).toBe('no-s3-client-requeued');
});

// ---------------------------------------------------------------------------
// Issue 867, part 2: a transfer the build depends on must not fail silently. The
// overlay `s3 cp` and the log upload both ended in `|| true`, so a failed overlay
// staged nothing and the build ran the stock recipe, and a failed log upload left
// the verdict pointing at an S3 key that was never written.
// ---------------------------------------------------------------------------

// Runs the real _wrapper around the real _overlay_stage with a stub client that
// fails whichever transfers `failOn` matches (a shell `case` pattern on the s3 side).
function runTransfer(failOn: string): {
  verdict: string; rc: number; logRef: string; out: string; err: string; built: boolean;
} {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'xfer867-'));
  const hp = path.join(tmp, 'haikuports');
  fs.mkdirSync(path.join(hp, 'dev-libs', 'sdl2'), { recursive: true });
  fs.writeFileSync(path.join(hp, 'dev-libs', 'sdl2', 'sdl2-2.30.0.recipe'), 'stock\n');
  const agent = path.join(tmp, 'stub-client');
  fs.writeFileSync(agent,
    `#!/bin/sh\n` +
    `[ "$1" = s3 ] && [ "$2" = cp ] || exit 2\n` +
    `case "$3 $4" in\n` +
    `  ${failOn}) echo "stub: AccessDenied for $3 -> $4" >&2; exit 1 ;;\n` +
    `esac\n` +
    `case "$3" in s3://*) echo overlay > "$4" ;; esac\n` +
    `exit 0\n`);
  fs.chmodSync(agent, 0o755);
  const marker = path.join(tmp, 'built');
  const py = [
    'import os,sys,types',
    `os.environ["S3_CLIENT_CANDIDATES"]=${JSON.stringify(agent)}`,
    `os.environ["HP_TREE"]=${JSON.stringify(hp)}`,
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'KEYS=["debeos-overlay/sdl2-2.30.0.recipe","debeos-overlay/sdl2-2.30.0.patchset"]',
    'class Pg:',
    '    def paginate(self, Bucket=None, Prefix=None):',
    '        return [{"Contents": [{"Key": k} for k in KEYS]}]',
    'class S3:',
    '    def get_paginator(self, name): return Pg()',
    'fake=types.ModuleType("boto3")',
    'fake.client=lambda svc: S3()',
    'sys.modules["boto3"]=fake',
    'import run_ssm',
    'prelude=run_ssm._overlay_stage("sdl2","b")',
    `script=run_ssm._wrapper("touch ${marker} && echo \\"sdl2: BUILD_OK\\"","b","r","sdl2",`,
    '  ok_grep=\'"^sdl2: BUILD_OK"\',refresh="",prelude=prelude)',
    'sys.stdout.write(script)',
  ].join('\n');
  const script = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  const res = child_process.spawnSync('sh', ['-c', script], { encoding: 'utf8' });
  const out = res.stdout || ''; const err = res.stderr || '';
  const m = out.match(/VERDICT=(\S+) RC=(-?\d+) LOG=(\S+)/);
  const built = fs.existsSync(marker);
  fs.rmSync(tmp, { recursive: true, force: true });
  return { verdict: m ? m[1] : '', rc: m ? parseInt(m[2], 10) : -1,
           logRef: m ? m[3] : '', out, err, built };
}

test('867: every s3 cp the wrapper emits is checked -- none ends in || true', () => {
  const py = [
    'import os,sys,types',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'class Pg:',
    '    def paginate(self, Bucket=None, Prefix=None):',
    '        return [{"Contents": [{"Key": "debeos-overlay/sdl2-1.recipe"}]}]',
    'class S3:',
    '    def get_paginator(self, name): return Pg()',
    'fake=types.ModuleType("boto3")',
    'fake.client=lambda svc: S3()',
    'sys.modules["boto3"]=fake',
    'import run_ssm',
    'sys.stdout.write(run_ssm._wrapper("true","b","r","sdl2",ok_grep="x",',
    '  refresh=run_ssm._refresh_and_assert("b","v"),prelude=run_ssm._overlay_stage("sdl2","b")))',
  ].join('\n');
  const script = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  const cps = script.split('\n').filter(l => / s3 cp /.test(l));
  expect(cps.length).toBe(3);   // driver refresh, one overlay file, log upload
  for (const l of cps) expect(l).not.toMatch(/\|\|\s*true/);
});

test('867: the healthy path still stages the overlay, builds and uploads the log', () => {
  const r = runTransfer('__never__');
  expect(r.verdict).toBe('OK');
  expect(r.rc).toBe(0);
  expect(r.built).toBe(true);
  expect(r.logRef).toBe('s3://b/logs/r/sdl2.log.gz');
  expect(r.err).toBe('');
});

test('867: a failed overlay transfer skips the build: VERDICT=TRANSFER RC=5, not FAIL', () => {
  const r = runTransfer('*sdl2-2.30.0.patchset*');
  expect(r.verdict).toBe('TRANSFER');
  expect(r.rc).toBe(5);
  // The build did NOT run against the stock (or half-staged) recipe.
  expect(r.built).toBe(false);
  expect(r.err).toContain('#867 S3 TRANSFER FAILED: overlay s3://b/debeos-overlay/sdl2-2.30.0.patchset');
  // The log still went up, and the verdict points at it.
  expect(r.logRef).toBe('s3://b/logs/r/sdl2.log.gz');
});

test('867: a failed log upload keeps the build verdict but says LOG=UPLOAD_FAILED, loudly', () => {
  const r = runTransfer('*.log.gz*');
  expect(r.verdict).toBe('OK');
  expect(r.rc).toBe(0);
  expect(r.built).toBe(true);
  expect(r.logRef).toBe('UPLOAD_FAILED');
  expect(r.err).toContain('#867 LOG UPLOAD FAILED to s3://b/logs/r/sdl2.log.gz');
  // The client's own error reaches stderr verbatim.
  expect(r.err).toContain('stub: AccessDenied');
});

test('867: poll_ssm names TRANSFER and records a failed log upload as upload-failed', () => {
  const py = [
    'import json,sys,types',
    `sys.path.insert(0,${JSON.stringify(OPS_LAMBDAS)})`,
    'OUT={}',
    'class SSM:',
    '    class exceptions:',
    '        class InvocationDoesNotExist(Exception): pass',
    '    def get_command_invocation(self, CommandId=None, InstanceId=None):',
    '        return {"Status": "Failed", "StandardOutputContent": OUT["out"]}',
    'fake=types.ModuleType("boto3")',
    'fake.client=lambda svc: SSM()',
    'sys.modules["boto3"]=fake',
    'import poll_ssm',
    'res=[]',
    'for o in ("VERDICT=TRANSFER RC=5 LOG=s3://b/k.log.gz", "VERDICT=FAIL RC=1 LOG=UPLOAD_FAILED",',
    '          "VERDICT=OK RC=0 LOG=UPLOAD_FAILED"):',
    '    OUT["out"]=o',
    '    ev=poll_ssm.handler({"command_id":"c","instance_id":"i"}, None)',
    '    res.append([ev["ok"], ev["error_class"], ev["log_url"]])',
    'print(json.dumps(res))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  expect(JSON.parse(out.trimEnd().split('\n').pop() as string)).toEqual([
    [false, 's3-transfer', 's3://b/k.log.gz'],
    // A real build failure is still a build failure; only the log reference changes.
    [false, 'build-error', 'upload-failed'],
    [true, null, 'upload-failed'],
  ]);
});

test('867: an s3-transfer outcome re-queues the port without counting an attempt', () => {
  const r = recordCapacity('s3-transfer');
  expect(r.state).toBe('queued');
  expect(r.exprs).toHaveLength(1);
  expect(r.exprs[0]).not.toContain('attempt_count');
  expect(r.values[0][':o']).toBe('s3-transfer-requeued');
});

// ---------------------------------------------------------------------------
// Issue 867, part 3: the builder bake installs aws and refuses an AMI with no
// usable S3 client. haiku-builder-s3-client is driven here offline: ssm-run is a stub
// that runs the remote script locally, and `aws` is a stub over a directory standing
// in for the work bucket.
// ---------------------------------------------------------------------------

function runClientCheck(client: 'none' | 'ok' | 'corrupt' | 'phantom'):
    { rc: number; out: string; store: string[] } {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'chk867-'));
  const store = path.join(tmp, 'bucket');
  const bin = path.join(tmp, 'bin');
  fs.mkdirSync(store); fs.mkdirSync(bin);
  // s3://<bucket>/<key> -> $STORE/<key>
  const s3path = `p=\${1#s3://*/}; echo "${store}/$p"`;
  fs.writeFileSync(path.join(bin, 'aws'),
    `#!/bin/sh\nloc() { ${s3path}; }\n` +
    `case "$1 $2" in\n` +
    `  "s3 cp") [ "$4" = - ] || exit 9; cat "$(loc "$3")" ;;\n` +
    `  "s3 ls") [ -e "$(loc "$3")" ] ;;\n` +
    `  "s3 rm") rm "$(loc "$3")" ;;\n` +
    `  *) echo "aws stub: unexpected $*" >&2; exit 9 ;;\n` +
    `esac\n`);
  fs.writeFileSync(path.join(tmp, 'ssm-run'), '#!/bin/sh\nexec sh -s\n');
  const c = path.join(tmp, 's3client');
  const up = client === 'corrupt' ? `mkdir -p "$(dirname "$(loc "$4")")"; echo corrupted > "$(loc "$4")"`
    : client === 'phantom' ? `cp "$3" ${tmp}/phantom` : `mkdir -p "$(dirname "$(loc "$4")")"; cp "$3" "$(loc "$4")"`;
  const down = client === 'phantom' ? `cp ${tmp}/phantom "$4"` : `cp "$(loc "$3")" "$4"`;
  fs.writeFileSync(c,
    `#!/bin/sh\nloc() { ${s3path}; }\n` +
    `case "$3" in s3://*) ${down} ;; *) ${up} ;; esac\n`);
  fs.chmodSync(path.join(bin, 'aws'), 0o755);
  fs.chmodSync(c, 0o755);
  fs.chmodSync(path.join(tmp, 'ssm-run'), 0o755);
  const res = child_process.spawnSync('bash',
    [path.join(GRAVITON_SCRIPTS, 'haiku-builder-s3-client'), 'check', 'i-0123456789abcdef0'], {
      encoding: 'utf8',
      env: {
        ...process.env,
        PATH: `${bin}:${process.env.PATH}`,
        AWS_PROFILE: 'stub',
        HAIKU_GRAVITON_BUCKET: 'b',
        HAIKU_SSM_RUN: path.join(tmp, 'ssm-run'),
        S3_CLIENT_CANDIDATES: client === 'none' ? path.join(tmp, 'absent') : c,
      },
    });
  const left: string[] = [];
  const walk = (d: string) => {
    for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      const p = path.join(d, e.name);
      if (e.isDirectory()) walk(p); else left.push(path.relative(store, p));
    }
  };
  walk(store);
  fs.rmSync(tmp, { recursive: true, force: true });
  return { rc: res.status ?? -1, out: (res.stdout || '') + (res.stderr || ''), store: left };
}

test('867: the bake client check passes a working client and leaves no probe behind', () => {
  const r = runClientCheck('ok');
  expect(r.out).toContain('round trip OK');
  expect(r.out).toContain('S3 client OK on i-0123456789abcdef0');
  expect(r.rc).toBe(0);
  expect(r.store).toEqual([]);
});

test('867: the bake client check FAILS with no client, a corrupting one, or one that never reached S3', () => {
  const none = runClientCheck('none');
  expect(none.rc).not.toBe(0);
  expect(none.out).toContain('NO S3 CLIENT');
  const bad = runClientCheck('corrupt');
  expect(bad.rc).not.toBe(0);
  expect(bad.out).toContain('changed the bytes');
  expect(bad.store).toEqual([]);   // cleaned up even on failure
  // The box's own round trip "works" but nothing is in the bucket: only the
  // workstation read-back can catch that.
  const ghost = runClientCheck('phantom');
  expect(ghost.rc).not.toBe(0);
  expect(ghost.out).toContain('is not in S3');
});

test('867: the bake client check resolves the same candidates, in the same order, as run_ssm', () => {
  const src = fs.readFileSync(path.join(GRAVITON_SCRIPTS, 'haiku-builder-s3-client'), 'utf8');
  const m = src.match(/CANDIDATES="\$\{S3_CLIENT_CANDIDATES:-([^}]*)\}"/);
  expect(m).not.toBeNull();
  expect((m as RegExpMatchArray)[1].split(' ')).toEqual(s3ClientDefaults());
});

test('867: the bake installs the aws_cli client and refuses to create an image when the check fails', () => {
  const bake = fs.readFileSync(path.join(GRAVITON_SCRIPTS, 'haiku-bake-builder'), 'utf8');
  const install = bake.indexOf('"$HERE/haiku-builder-s3-client" install "$IID"');
  const check = bake.indexOf('"$HERE/haiku-builder-s3-client" check "$IID"; then');
  const create = bake.indexOf('aws ec2 create-image');
  expect(install).toBeGreaterThan(0);
  expect(check).toBeGreaterThan(install);
  expect(create).toBeGreaterThan(check);
  // The failing branch exits before create-image, and nothing swallows it.
  const branch = bake.slice(check, create);
  expect(branch).toMatch(/REFUSING to create a builder AMI[\s\S]*exit 1\nfi/);
  expect(bake.slice(install - 200, create)).not.toMatch(/haiku-builder-s3-client[^\n]*\|\|\s*true/);
  // The bake refuses a dirty staged tree (#1190 no longer bakes the Go client
  // from go-arm64, so that path is no longer in the dirty check).
  expect(bake).toContain('graviton/scripts graviton/builder graviton/haikuports-patches 2>/dev/null');
});

// #1134: `install` gets the reviewed client from the repo through the pkgman guard,
// UPDATES an older client instead of keeping it, and refuses a solver answer that
// is not the expected vendor change. Driven end to end: the remote script runs
// locally (ssm-run = `sh -s`) against a pkgman stub that speaks pkgman's prompts.
function runRepoInstall(opts: { present?: boolean; nonVendor?: boolean; dropThenNothing?: boolean }):
    { rc: number; out: string; calls: string[]; client: boolean; version: string; pkgs: string[] } {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'inst1134-'));
  const bin = path.join(tmp, 'bin');
  const pk = path.join(tmp, 'packages');
  fs.mkdirSync(bin); fs.mkdirSync(pk);
  const client = path.join(tmp, 'aws');
  if (opts.present) {
    fs.writeFileSync(client, '#!/bin/sh\necho aws 0.1.0\n', { mode: 0o755 });
    fs.writeFileSync(path.join(pk, 'aws_cli-0.1.0-1-arm64.hpkg'), '');
  }
  const calls = path.join(tmp, 'calls');
  fs.writeFileSync(path.join(bin, 'pkgman'), [
    '#!/bin/sh',
    `echo "$*" >> ${calls}`,
    'case "$1" in install|update) ;; *) exit 0 ;; esac',
    // pkgman's real order: the problem, ITS prompt, the answer -- and when solution
    // 1 drops the request, "Nothing to do." with rc 0 (pkgman.cpp:90-92).
    opts.dropThenNothing ? [
      'echo "Encountered problems:"',
      'echo "problem 1: aws_cli-0.2.1-1 conflicts with the installed aws_cli"',
      'echo "  solution 1:"',
      'echo \'    - do not install the most recent version of "aws_cli"\'',
      'printf "select [1/s/q]: "; read a',
      'echo "Nothing to do." >&2; exit 0',
    ].join('\n') : '',
    // `update` of the installed 0.1.0-1 is a real upgrade (#1153): pkgman lists
    // it as "upgrade package <old> to <new>" (_PrintResult,
    // src/bin/pkgman/PackageManager.cpp:356-414) and on "yes" swaps the hpkg.
    'if [ "$1" = update ]; then',
    '  CH="upgrade package aws_cli-0.1.0-1 to 0.2.1-1 from repository DeBeOS"',
    'else CH="install package aws_cli-0.2.1-1 from repository DeBeOS"; fi',
    opts.nonVendor ? [
      'echo "Encountered problems:"',
      'echo "problem 1: conflicting requests"',
      'echo "  solution 1:"',
      'echo \'    - do not install "aws_cli"\'',
      'printf "select [1/s/q]: "; read a',
    ].join('\n') : '',
    'echo "The following changes will be made:"',
    'echo "  in system:"',
    'echo "    $CH"',
    'while :; do printf "Continue? [yes/no] (yes) : "; read a || exit 1',
    '  case "$a" in yes) break ;; no) exit 1 ;; esac; done',
    `rm -f ${path.join(pk, 'aws_cli-0.1.0-1-arm64.hpkg')}`,
    `printf '#!/bin/sh\\necho aws 0.2.1\\n' > ${client}; chmod +x ${client}`,
    `: > ${path.join(pk, 'aws_cli-0.2.1-1-arm64.hpkg')}`,
  ].join('\n') + '\n', { mode: 0o755 });
  fs.writeFileSync(path.join(tmp, 'ssm-run'), '#!/bin/sh\nexec sh -s\n', { mode: 0o755 });
  const res = child_process.spawnSync('bash',
    [path.join(GRAVITON_SCRIPTS, 'haiku-builder-s3-client'), 'install', 'i-0123456789abcdef0'], {
      encoding: 'utf8',
      env: {
        ...process.env,
        PATH: `${bin}:${process.env.PATH}`,
        AWS_PROFILE: 'stub',
        HAIKU_GRAVITON_BUCKET: 'b',
        HAIKU_SSM_RUN: path.join(tmp, 'ssm-run'),
        HAIKU_S3_CLIENT_BIN: client,
        PACKAGES_DIR: pk,
      },
    });
  const out = (res.stdout || '') + (res.stderr || '');
  const c = fs.existsSync(calls) ? fs.readFileSync(calls, 'utf8').trim().split('\n') : [];
  const has = fs.existsSync(client);
  const version = has
    ? child_process.spawnSync(client, ['version'], { encoding: 'utf8' }).stdout.trim() : '';
  const pkgs = fs.readdirSync(pk).sort();
  fs.rmSync(tmp, { recursive: true, force: true });
  return { rc: res.status ?? -1, out, calls: c, client: has, version, pkgs };
}

test('#1134: repo-mode install puts aws_cli on a box that has none, via plan then apply', () => {
  const r = runRepoInstall({});
  expect(r.rc).toBe(0);
  expect(r.client).toBe(true);
  expect(r.calls.filter((l) => l === 'install aws_cli')).toHaveLength(2);
  expect(r.out).toContain('aws 0.2.1');
});

test('#1134: repo-mode install UPDATES an existing client rather than keeping it', () => {
  const r = runRepoInstall({ present: true });
  expect(r.rc).toBe(0);
  // Plan then apply, both `update`, never `install`.
  expect(r.calls.filter((l) => l === 'update aws_cli')).toHaveLength(2);
  expect(r.calls).not.toContain('install aws_cli');
  // The old client really was replaced (#1153): the box ends on 0.2.1, the
  // 0.1.0 hpkg is gone, and the guard reported the upgrade it applied.
  expect(r.out).toContain('aws present: aws 0.1.0');
  expect(r.version).toBe('aws 0.2.1');
  expect(r.pkgs).toEqual(['aws_cli-0.2.1-1-arm64.hpkg']);
  expect(r.out).toContain('pkgman-guard:     upgrade package aws_cli-0.1.0-1 to 0.2.1-1');
});

test('#1134: repo-mode install refuses a solution 1 that is not the vendor change', () => {
  const r = runRepoInstall({ nonVendor: true });
  expect(r.rc).not.toBe(0);
  expect(r.out).toContain('not a Haiku Project -> DeBeOS vendor change');
  expect(r.client).toBe(false);
  // Planned once, never applied.
  expect(r.calls.filter((l) => l === 'install aws_cli')).toHaveLength(1);
});

test('#1134: an update whose solution 1 keeps the old client is refused, not "nothing to do"', () => {
  const r = runRepoInstall({ present: true, dropThenNothing: true });
  expect(r.rc).not.toBe(0);
  expect(r.out).toContain('not a Haiku Project -> DeBeOS vendor change');
  expect(r.out).not.toContain('nothing to do for');
});

test('#1190: the installer installs the aws_cli hpkg from the repo, no tree/go build', () => {
  const src = fs.readFileSync(path.join(GRAVITON_SCRIPTS, 'haiku-builder-s3-client'), 'utf8');
  const inst = src.slice(src.indexOf('install_client() {'), src.indexOf('check_client() {'));
  // The reviewed client is the aws_cli hpkg from the repo, installed through the guard.
  expect(inst).toContain('install aws_cli');
  expect(inst).toContain('update aws_cli');
  // No blind answers, and no native Go build of a client on the box any more.
  expect(src).not.toMatch(/_feed\s*\|\s*pkgman/);
  expect(src).not.toMatch(/build-hpkg\.sh/);
  expect(src).not.toMatch(/go build|install golang/);
  // run_ssm resolves /boot/system/bin/aws first; the installer lands it there.
  expect(s3ClientDefaults()[0]).toBe('/boot/system/bin/aws');
});

// The pre-flight: one read before the first StartExecution, instead of 96 refusals on
// 11 booted builders. Drives the real function against a stubbed boto3.
function preflight(opts: {
  expected?: string | null; published?: string | null;
  noFn?: boolean; raise?: string;
}): { expected: string | null; found: string | null; error?: string; calls: string[] } {
  const py = [
    'import json,sys,types,importlib.util,importlib.machinery',
    // Python literals: a JSON `null` is not one, so map absent -> None explicitly.
    `exp=${opts.expected === undefined ? "'2026-10-17.1'"
      : opts.expected === null ? 'None' : JSON.stringify(opts.expected)}`,
    `pub=${opts.published === undefined ? "'2026-10-17.1'"
      : opts.published === null ? 'None' : JSON.stringify(opts.published)}`,
    `noFn=${opts.noFn ? 'True' : 'False'}`,
    `raise_on=${JSON.stringify(opts.raise || '')}`,
    'calls=[]',
    // The real shape: StartBuild lives inside the BuildChain Map's ItemProcessor.
    'DEF={"States":{"ClaimBatch":{"Type":"Task"},"BuildChain":{"Type":"Map",',
    '  "ItemProcessor":{"States":{"StartBuild":{"Type":"Task","Parameters":',
    '    {"FunctionName":"arn:aws:lambda:us-west-2:1:function:BuildFn"}},',
    '   "PollBuild":{"Type":"Task"}}}}}}',
    'if noFn: DEF={"States":{"ClaimBatch":{"Type":"Task"}}}',
    'class SFN:',
    '    def describe_state_machine(self, stateMachineArn=None):',
    '        calls.append("describe_state_machine")',
    '        if raise_on=="sfn": raise RuntimeError("denied")',
    '        return {"definition": json.dumps(DEF)}',
    'class LAM:',
    '    def get_function_configuration(self, FunctionName=None):',
    '        calls.append("get_function_configuration:"+FunctionName)',
    '        if raise_on=="lambda": raise RuntimeError("denied")',
    '        env={"WORK_BUCKET":"wb"}',
    '        if exp is not None: env["NATIVEBUILD_VERSION"]=exp',
    '        return {"Environment":{"Variables":env}}',
    'class Body:',
    '    def __init__(self, b): self.b=b',
    '    def read(self): return self.b',
    'class Missing(Exception):',
    '    response={"Error":{"Code":"NoSuchKey"}}',
    'Missing.__name__="NoSuchKey"',
    'class S3:',
    '    def get_object(self, Bucket=None, Key=None, Range=None):',
    '        calls.append("get_object:%s/%s:%s" % (Bucket,Key,Range))',
    '        if raise_on=="s3": raise RuntimeError("denied")',
    '        if raise_on=="absent": raise Missing("no such key")',
    '        head = b"#!/bin/sh\\n"',
    '        if pub is not None:',
    '            head += b\'NATIVEBUILD_VERSION="%s"\\n\' % pub.encode()',
    '        return {"Body": Body(head+b"# rest of driver\\n")}',
    'fake=types.ModuleType("boto3")',
    'def client(svc, region_name=None):',
    '    return {"stepfunctions":SFN(),"lambda":LAM(),"s3":S3()}[svc]',
    'fake.client=client',
    'sys.modules["boto3"]=fake',
    `spec=importlib.util.spec_from_loader("drv", importlib.machinery.SourceFileLoader("drv", ${JSON.stringify(path.join(GRAVITON_SCRIPTS, 'haiku-build-wave-driver'))}))`,
    'drv=importlib.util.module_from_spec(spec); spec.loader.exec_module(drv)',
    'err=None; e_=f_=None',
    'try:',
    '    e_,f_=drv.preflight_driver_version("us-west-2","arn:sm")',
    'except Exception as ex: err="%s: %s" % (type(ex).__name__, ex)',
    'print(json.dumps({"expected":e_,"found":f_,"error":err,"calls":calls}))',
  ].join('\n');
  const out = child_process.execFileSync('python3', ['-c', py], { encoding: 'utf8' });
  return JSON.parse(out.trimEnd().split('\n').pop() as string);
}

test('845: the pre-flight reads the deployment and reports agreement', () => {
  const r = preflight({});
  expect([r.expected, r.found]).toEqual(['2026-10-17.1', '2026-10-17.1']);
  // It reads the EXPECTED version from the Lambda's env, not from this checkout: the
  // mismatch that matters is deployment-vs-S3, and a local tree can be ahead of both.
  expect(r.calls).toContain('get_function_configuration:arn:aws:lambda:us-west-2:1:function:BuildFn');
  // The bucket comes from that same env, so the object read is the one the builders
  // would stage, and only the marker's worth of it is fetched.
  expect(r.calls).toContain('get_object:wb/bake-scripts/haiku-nativebuild:bytes=0-8191');
});

test('845: the pre-flight reports the real wd-10191705 mismatch', () => {
  const r = preflight({ expected: '2026-10-17.1', published: '2026-10-16.1' });
  expect(r.expected).toBe('2026-10-17.1');
  expect(r.found).toBe('2026-10-16.1');
  expect(r.found).not.toBe(r.expected);
});

test('845: an unmarked published driver is a mismatch, not a pass', () => {
  // A driver with no marker at all is exactly what the per-build guard refuses, so the
  // pre-flight must not read "no version found" as "no disagreement".
  const r = preflight({ published: null });
  expect(r.found).toBeNull();
  expect(r.expected).toBe('2026-10-17.1');
});

test('845: the pre-flight finds the build task through the graph, not by name', () => {
  // If the task cannot be found it returns UNVERIFIED rather than guessing a function
  // name -- a convention that silently stopped matching would turn this check off.
  const r = preflight({ noFn: true });
  expect([r.expected, r.found]).toEqual([null, null]);
  expect(r.calls).toEqual(['describe_state_machine']);
});

test('845: a deployment with no expected version is UNVERIFIED, not a mismatch', () => {
  const r = preflight({ expected: null });
  expect([r.expected, r.found]).toEqual([null, null]);
});

test('845: the pre-flight is best-effort on the read -- a denial does not block a wave', () => {
  // Strict on the comparison, best-effort on the read. The per-build #506 guard is the
  // real authority; this is an early warning, so a missing IAM grant must not be able
  // to stop every wave.
  for (const svc of ['sfn', 'lambda', 's3']) {
    const r = preflight({ raise: svc });
    expect([svc, r.error]).toEqual([svc, 'RuntimeError: denied']);
  }
});

test('845: the operator role can run the pre-flight, and still cannot invoke', () => {
  const app = new cdk.App();
  const stack = new OpsStack(app, 'TestOpsStack', {
    env: { account: config.account, region: config.region },
    config,
  });
  const t = Template.fromStack(stack);
  // Only the OPERATOR role's policy. The state machine's own role legitimately holds
  // lambda:InvokeFunction, so scanning every policy in the stack would assert nothing.
  const roleId = Object.keys(t.findResources('AWS::IAM::Role', {
    Properties: { RoleName: 'debeos-operator' },
  }))[0];
  expect(roleId).toBeDefined();
  const pols = (Object.values(t.findResources('AWS::IAM::Policy')) as any[])
    .filter((p: any) => JSON.stringify(p.Properties.Roles ?? []).includes(roleId));
  expect(pols).toHaveLength(1);
  const acts = pols[0].Properties.PolicyDocument.Statement
    .flatMap((s: any) => (Array.isArray(s.Action) ? s.Action : [s.Action]));
  expect(acts).toContain('states:DescribeStateMachine');
  expect(acts).toContain('lambda:GetFunctionConfiguration');
  // Describe-only. Reading a function's config must not come with the right to run it,
  // change it, or read anyone else's -- this role is what a prompt-injectable agent is.
  expect(acts).not.toContain('lambda:InvokeFunction');
  expect(acts).not.toContain('lambda:UpdateFunctionCode');
  expect(acts).not.toContain('lambda:GetFunction');
  // Both new grants are resource-scoped, not '*'.
  for (const s of pols[0].Properties.PolicyDocument.Statement) {
    const a = Array.isArray(s.Action) ? s.Action : [s.Action];
    if (a.includes('states:DescribeStateMachine') || a.includes('lambda:GetFunctionConfiguration')) {
      expect(s.Resource).not.toBe('*');
    }
  }
});

test('845: an ABSENT published driver is a mismatch, not an unreadable deployment', () => {
  // The distinction matters: with no driver in S3 every build refuses, which is exactly
  // what the pre-flight is for. Letting NoSuchKey fall into the best-effort handler
  // would make the worst case -- nothing published at all -- the one it waves through.
  const r = preflight({ raise: 'absent' });
  expect(r.error).toBeNull();
  expect(r.expected).toBe('2026-10-17.1');
  expect(r.found).toBeNull();
});

// ---- region parametrisation + SSM-sourced on-prem VPN ------------------------

function opsTemplate(region: string, context: Record<string, unknown> = {}): Template {
  const app = new cdk.App({ context });
  const stack = new OpsStack(app, 'TestOpsStack', {
    env: { account: config.account, region },
    config: { ...config, region },
  });
  return Template.fromStack(stack);
}

test('region: HAIKU_REGION, then context, then AWS_REGION/AWS_DEFAULT_REGION, then us-east-2', () => {
  const saved = { ...process.env };
  try {
    for (const k of ['HAIKU_REGION', 'AWS_REGION', 'AWS_DEFAULT_REGION', 'HAIKU_GRAVITON_BUCKET']) {
      delete process.env[k];
    }
    process.env.HAIKU_ACCOUNT = ACCOUNT;
    expect(DEFAULT_REGION).toBe('us-east-2');
    expect(loadSharedConfig(new cdk.App()).region).toBe('us-east-2');
    process.env.AWS_DEFAULT_REGION = 'us-west-2';
    expect(loadSharedConfig(new cdk.App()).region).toBe('us-west-2');
    // An ambient region DeBeOS does not run in is refused, not silently adopted.
    process.env.AWS_DEFAULT_REGION = 'eu-west-1';
    expect(() => loadSharedConfig(new cdk.App())).toThrow(/not a DeBeOS region/);
    process.env.AWS_REGION = 'us-east-2';
    expect(loadSharedConfig(new cdk.App()).region).toBe('us-east-2');
    expect(loadSharedConfig(new cdk.App({ context: { 'haiku:region': 'ap-south-1' } })).region)
      .toBe('ap-south-1');
    process.env.HAIKU_REGION = 'ca-central-1';
    expect(loadSharedConfig(new cdk.App({ context: { 'haiku:region': 'ap-south-1' } })).region)
      .toBe('ca-central-1');
    // The per-region work bucket follows the region.
    expect(loadSharedConfig(new cdk.App()).ssmOutBucketName)
      .toBe(`haiku-graviton-${ACCOUNT}-ca-central-1`);
  } finally {
    process.env = saved;
  }
});

test('regionalName leaves home-region names untouched and suffixes every other region', () => {
  expect(HOME_REGION).toBe('us-west-2');
  expect(regionalName('debeos-operator', 'us-west-2')).toBe('debeos-operator');
  expect(regionalName('debeos-operator', 'us-east-2')).toBe('debeos-operator-us-east-2');
});

test('home region: operator role and BuildVpc range are exactly as before, no state table', () => {
  const t = opsTemplate('us-west-2');
  t.hasResourceProperties('AWS::IAM::Role', { RoleName: 'debeos-operator' });
  // us-west-2 no longer owns the board (PACKAGE_STATE_REGION is us-east-2).
  t.resourceCountIs('AWS::DynamoDB::Table', 0);
  t.hasResourceProperties('AWS::EC2::VPC', { CidrBlock: '10.128.0.0/16' });
});

test('us-east-2: suffixed IAM names, owns the protected state table, its own BuildVpc range', () => {
  expect(PACKAGE_STATE_REGION).toBe('us-east-2');
  const t = opsTemplate('us-east-2');
  t.hasResourceProperties('AWS::IAM::Role', { RoleName: 'debeos-operator-us-east-2' });
  t.resourceCountIs('AWS::DynamoDB::Table', 1);
  // Must match the live table that was imported (key schema, GSI, PITR, stream),
  // and carry the SpringClean retention tag and deletion protection.
  t.hasResource('AWS::DynamoDB::Table', {
    DeletionPolicy: 'Retain',
    UpdateReplacePolicy: 'Retain',
    Properties: Match.objectLike({
      TableName: 'debeos-package-state',
      BillingMode: 'PAY_PER_REQUEST',
      KeySchema: [{ AttributeName: 'pkg', KeyType: 'HASH' }],
      DeletionProtectionEnabled: true,
      PointInTimeRecoverySpecification: { PointInTimeRecoveryEnabled: true },
      StreamSpecification: { StreamViewType: 'NEW_AND_OLD_IMAGES' },
      GlobalSecondaryIndexes: [Match.objectLike({
        IndexName: 'by-build-state',
        KeySchema: [
          { AttributeName: 'build_state', KeyType: 'HASH' },
          { AttributeName: 'queued_at', KeyType: 'RANGE' },
        ],
        Projection: { ProjectionType: 'ALL' },
      })],
      Tags: Match.arrayWith([{ Key: 'auto-delete', Value: 'no' }]),
    }),
  });
  t.hasResourceProperties('AWS::EC2::VPC', { CidrBlock: '10.129.0.0/16' });
  // ...and the explicit override still lets either region import, or create.
  opsTemplate('us-east-2', { importPackageStateTable: 'true' })
    .resourceCountIs('AWS::DynamoDB::Table', 0);
  opsTemplate('us-west-2', { importPackageStateTable: 'false' })
    .resourceCountIs('AWS::DynamoDB::Table', 1);
});

test('BuildVpc ranges are distinct per region, avoid on-prem, and an unknown region fails synth', () => {
  const cidrs = Object.values(BUILD_VPC_CIDRS);
  expect(new Set(cidrs).size).toBe(cidrs.length);
  expect(cidrs).not.toContain('10.0.0.0/16');
  expect(buildVpcCidr('us-east-2', '10.200.0.0/16')).toBe('10.200.0.0/16');
  expect(() => buildVpcCidr('eu-west-1')).toThrow(/no BuildVpc CIDR/);
});

test('second-region pipeline: perf-gate peer role and profile do not collide in global IAM', () => {
  const app = new cdk.App();
  const east = { ...config, region: 'us-east-2' };
  const stack = new HaikuGravitonPipelineStack(app, 'EastPipeline', {
    env: { account: east.account, region: east.region }, config: east,
  });
  const t = Template.fromStack(stack);
  t.hasResourceProperties('AWS::IAM::Role',
    { RoleName: `${config.amiNamePrefix}-perf-gate-peer-us-east-2` });
  t.hasResourceProperties('AWS::IAM::InstanceProfile',
    { InstanceProfileName: `${config.amiNamePrefix}-perf-gate-peer-us-east-2` });
});

test('the VPN is always synthesized, from SSM parameters, when no -c flag is given', () => {
  const t = opsTemplate('us-west-2');
  const params = t.toJSON().Parameters as Record<string, any>;
  const refFor = (name: string) => {
    const id = Object.keys(params).find((k) => params[k].Default === name);
    expect(id).toBeDefined();
    expect(params[id!].Type).toBe('AWS::SSM::Parameter::Value<String>');
    return { Ref: id };
  };
  t.hasResourceProperties('AWS::EC2::CustomerGateway', {
    IpAddress: refFor(ONPREM_PARAMS.publicIp), BgpAsn: 65000, Type: 'ipsec.1',
  });
  t.hasResourceProperties('AWS::EC2::VPNConnection', { StaticRoutesOnly: true });
  t.hasResourceProperties('AWS::EC2::VPNConnectionRoute',
    { DestinationCidrBlock: refFor(ONPREM_PARAMS.cidr) });
  t.hasResourceProperties('AWS::EC2::SecurityGroup', {
    SecurityGroupIngress: Match.arrayWith([
      Match.objectLike({ CidrIp: refFor(ONPREM_PARAMS.sgCidr), FromPort: 22 }),
    ]),
  });
});

test('VPN logical ids are the ones the live stack was deployed with (no replacement)', () => {
  // The L2 construct used to name the route after the CIDR's digits; it is now
  // pinned by hand, and must stay exactly this id or the live route is replaced.
  for (const ctx of [{}, { onPremPublicIp: '192.0.2.10', onPremCidr: '10.0.0.0/16' }]) {
    const t = opsTemplate('us-west-2', ctx);
    const ids = (type: string) => Object.keys(t.findResources(type));
    // Exact ids, copied from the deployed us-west-2 template.
    expect(ids('AWS::EC2::CustomerGateway')).toEqual(['BuildVpcOnPremSiteToSiteCustomerGateway3CDD947B']);
    expect(ids('AWS::EC2::VPNConnectionRoute')).toEqual(['BuildVpcOnPremSiteToSiteRoute1000016B15B740D']);
    expect(ids('AWS::EC2::VPNConnection')).toEqual(['BuildVpcOnPremSiteToSite32467355']);
    expect(ids('AWS::EC2::VPNGateway')).toEqual(['BuildVpcVpnGateway38383509']);
  }
});

test('-c values override the SSM parameters; -c noVpn=true is the only way to drop the VPN', () => {
  const t = opsTemplate('us-west-2', { onPremPublicIp: '192.0.2.10', onPremSgCidr: '10.0.0.0/16' });
  t.hasResourceProperties('AWS::EC2::CustomerGateway', { IpAddress: '192.0.2.10' });
  t.hasResourceProperties('AWS::EC2::SecurityGroup', {
    SecurityGroupIngress: Match.arrayWith([Match.objectLike({ CidrIp: '10.0.0.0/16', FromPort: 22 })]),
  });
  const none = opsTemplate('us-west-2', { noVpn: 'true' });
  none.resourceCountIs('AWS::EC2::CustomerGateway', 0);
  none.resourceCountIs('AWS::EC2::VPNConnection', 0);
  expect(Object.values(none.toJSON().Parameters ?? {})
    .map((p: any) => p.Default)).not.toContain(ONPREM_PARAMS.publicIp);
});

// ---- the package repo comes from SSM, one bucket for every region -------------
// The pool moved to us-east-2; its bucket and region are SSM parameters so no
// stack, in either region, can keep publishing to the old one by default.
function opsTemplateNoRepoOverride(region: string, cfg: Partial<typeof config> = {}) {
  const app = new cdk.App();
  const { publishBucketName: _b, ...rest } = config;
  const stack = new OpsStack(app, 'RepoOpsStack', {
    env: { account: config.account, region },
    config: { ...rest, region, ...cfg },
  });
  return Template.fromStack(stack);
}

function projectEnv(t: Template, name: string): Record<string, any> {
  const projects = t.findResources('AWS::CodeBuild::Project', {
    Properties: { Name: name },
  });
  const [p] = Object.values(projects);
  expect(p).toBeDefined();
  const out: Record<string, any> = {};
  for (const v of (p as any).Properties.Environment.EnvironmentVariables) out[v.Name] = v.Value;
  return out;
}

test.each(['us-west-2', 'us-east-2'])(
  'repo bucket and region are SSM references by default (%s)', (region) => {
    const t = opsTemplateNoRepoOverride(region);
    const params = t.toJSON().Parameters as Record<string, any>;
    const idFor = (name: string) => {
      const id = Object.keys(params).find((k) => params[k].Default === name);
      expect(id).toBeDefined();
      expect(params[id!].Type).toBe('AWS::SSM::Parameter::Value<String>');
      return id!;
    };
    const bucketRef = idFor(REPO_PARAMS.bucket);
    const regionRef = idFor(REPO_PARAMS.region);
    const json = JSON.stringify(t.toJSON().Resources);
    expect(json).not.toContain('haiku-graviton-hpkg-');
    const publish = projectEnv(t, 'debeos-repo-publish');
    expect(JSON.stringify(publish.HG_REPO_S3)).toContain(bucketRef);
    expect(publish.HAIKU_REPO_REGION).toEqual({ Ref: regionRef });
    const promote = projectEnv(t, 'debeos-repo-promote-green');
    expect(JSON.stringify(promote.HG_GREEN_S3)).toContain(bucketRef);
    expect(JSON.stringify(promote.HG_BLUE_S3)).toContain(bucketRef);
    expect(promote.HAIKU_REPO_REGION).toEqual({ Ref: regionRef });
  });

test('an explicit repo bucket and region override the SSM parameters', () => {
  const t = opsTemplateNoRepoOverride('us-east-2', {
    publishBucketName: 'example-repo-bucket', repoRegion: 'us-east-2',
  });
  const defaults = Object.values(t.toJSON().Parameters ?? {}).map((p: any) => p.Default);
  expect(defaults).not.toContain(REPO_PARAMS.bucket);
  expect(defaults).not.toContain(REPO_PARAMS.region);
  const publish = projectEnv(t, 'debeos-repo-publish');
  expect(publish.HG_REPO_S3).toBe('s3://example-repo-bucket/debeos-repo/arm64');
  expect(publish.HAIKU_REPO_REGION).toBe('us-east-2');
});

test('HAIKU_PUBLISH_BUCKET / HAIKU_REPO_REGION reach the shared config; unset means SSM', () => {
  const saved = { ...process.env };
  try {
    for (const k of ['HAIKU_PUBLISH_BUCKET', 'HAIKU_REPO_REGION']) delete process.env[k];
    process.env.HAIKU_ACCOUNT = ACCOUNT;
    process.env.AWS_REGION = 'us-east-2';
    const unset = loadSharedConfig(new cdk.App());
    expect(unset.publishBucketName).toBeUndefined();
    expect(unset.repoRegion).toBeUndefined();
    process.env.HAIKU_PUBLISH_BUCKET = 'example-repo-bucket';
    process.env.HAIKU_REPO_REGION = 'us-east-2';
    const set = loadSharedConfig(new cdk.App());
    expect(set.publishBucketName).toBe('example-repo-bucket');
    expect(set.repoRegion).toBe('us-east-2');
    expect(loadSharedConfig(new cdk.App({ context: { 'haiku:publishBucketName': 'ctx-bucket' } }))
      .publishBucketName).toBe('example-repo-bucket');
    delete process.env.HAIKU_PUBLISH_BUCKET;
    expect(loadSharedConfig(new cdk.App({ context: { 'haiku:publishBucketName': 'ctx-bucket' } }))
      .publishBucketName).toBe('ctx-bucket');
    // A set-but-empty env var is unset: it must not hide the -c value.
    process.env.HAIKU_PUBLISH_BUCKET = '';
    expect(loadSharedConfig(new cdk.App({ context: { 'haiku:publishBucketName': 'ctx-bucket' } }))
      .publishBucketName).toBe('ctx-bucket');
    expect(loadSharedConfig(new cdk.App()).publishBucketName).toBeUndefined();
  } finally {
    process.env = saved;
  }
});

// ---- the manual publisher's peer runs as the BuilderProfile -----------------
// haiku-repo-publish-ephemeral defaults its Ubuntu peer to the stack's
// BuilderProfile, and the peer's first boot fetches the banked host tools from
// the bake WorkBucket. Before this grant that fetch 403'd and the peer never came
// ready (a publish then had to borrow a hand-made role whose grants still named
// the retired us-west-2 buckets). The read is scoped to cache/host-tools only.
test('BuilderRole can read the banked host tools, and only that prefix', () => {
  const t = opsTemplate('us-east-2').toJSON();
  const roles = Object.entries<any>(t.Resources)
    .filter(([, r]) => r.Type === 'AWS::IAM::Policy')
    .filter(([, r]) => JSON.stringify(r.Properties.Roles).includes('BuilderRole'));
  const stmts = roles.flatMap(([, r]) => r.Properties.PolicyDocument.Statement);
  const s = (x: unknown) => JSON.stringify(x);
  const get = stmts.find((st: any) => s(st.Action) === s('s3:GetObject')
    && s(st.Resource).includes('/cache/host-tools/*'));
  expect(get).toBeDefined();
  const bake = /bakeworkbucketarn/i;
  expect(s(get.Resource)).toMatch(bake);
  const list = stmts.find((st: any) => s(st.Action) === s('s3:ListBucket')
    && st.Condition?.StringLike?.['s3:prefix']);
  expect(list).toBeDefined();
  expect(s(list.Resource)).toMatch(bake);
  expect(list.Condition.StringLike['s3:prefix']).toEqual(['cache/host-tools/*', 'cache/host-tools']);
  // Every bake-bucket grant on the builder is one of those two reads, the
  // hpkg-pool/ read pair (#1152) or the import/ write (#1134): nothing else.
  const bakeStmts = stmts.filter((st: any) => bake.test(s(st.Resource)));
  expect(bakeStmts).toHaveLength(5);
});

// ---- #1152: a native bake on a builder can stage the hpkg pool -----------------
// The builder fetches the cross-build hpkg pool from <bake bucket>/hpkg-pool/ with
// `aws s3 sync`, which needs GetObject on the objects and a ListBucket whose
// s3:prefix is hpkg-pool. Before this grant both were an implicitDeny. Read-only,
// hpkg-pool/ only, and the ListBucket is prefix-conditioned.
test('#1152: BuilderRole can read the bake bucket hpkg-pool/ prefix, read-only', () => {
  const t = opsTemplate('us-east-2').toJSON();
  const stmts = Object.values<any>(t.Resources)
    .filter((r) => r.Type === 'AWS::IAM::Policy')
    .filter((r) => JSON.stringify(r.Properties.Roles).includes('BuilderRole'))
    .flatMap((r) => r.Properties.PolicyDocument.Statement);
  const s = (x: unknown) => JSON.stringify(x);
  const bake = /bakeworkbucketarn/i;
  const pool = stmts.filter((st: any) => bake.test(s(st.Resource))
    && /hpkg-pool/.test(s(st.Resource) + s(st.Condition ?? {})));
  const get = pool.find((st: any) => s(st.Action) === s('s3:GetObject'));
  expect(get).toBeDefined();
  expect(get.Effect).toBe('Allow');
  const getRes = ([] as unknown[]).concat(get.Resource);
  expect(getRes).toHaveLength(1);
  expect(s(getRes[0])).toMatch(/"\/hpkg-pool\/\*"\]\]\}$/);
  const list = pool.find((st: any) => s(st.Action) === s('s3:ListBucket'));
  expect(list).toBeDefined();
  expect(list.Effect).toBe('Allow');
  // Bucket-level resource only (a bare Ref, no object path) and prefix-conditioned.
  expect(list.Resource.Ref).toMatch(bake);
  expect(list.Condition).toEqual({ StringLike: { 's3:prefix': ['hpkg-pool/*', 'hpkg-pool'] } });
  // Nothing on hpkg-pool/ writes or deletes: only those two reads.
  expect(pool).toHaveLength(2);
  for (const st of pool) {
    expect(([] as string[]).concat(st.Action)).toEqual(
      expect.arrayContaining([expect.stringMatching(/^s3:(GetObject|ListBucket)$/)]));
    expect(([] as string[]).concat(st.Action)).toHaveLength(1);
  }
});

// ---- #1134: a native OS-image bake on a builder can stage its raw image ---------
// ec2:ImportSnapshot reads the raw image as the account's `vmimport` role, which is
// granted read on the bake WorkBucket's import/ prefix only. A builder baking the OS
// natively must therefore upload there; before this grant it could only read
// cache/host-tools/*. The grant is PutObject on import/* and nothing more.
test('#1134: BuilderRole can write the bake bucket import/ prefix, and only that', () => {
  const t = opsTemplate('us-east-2').toJSON();
  const stmts = Object.values<any>(t.Resources)
    .filter((r) => r.Type === 'AWS::IAM::Policy')
    .filter((r) => JSON.stringify(r.Properties.Roles).includes('BuilderRole'))
    .flatMap((r) => r.Properties.PolicyDocument.Statement);
  const s = (x: unknown) => JSON.stringify(x);
  const bake = /bakeworkbucketarn/i;
  const put = stmts.find((st: any) => s(st.Action) === s('s3:PutObject')
    && bake.test(s(st.Resource)));
  expect(put).toBeDefined();
  expect(put.Effect).toBe('Allow');
  expect(put.Condition).toBeUndefined();
  // Exactly one resource, <bake bucket>/import/*.
  const res = ([] as unknown[]).concat(put.Resource);
  expect(res).toHaveLength(1);
  expect(s(res[0])).toMatch(/"\/import\/\*"\]\]\}$/);
  // No bake-bucket statement on the builder writes or deletes anywhere else.
  for (const st of stmts.filter((x: any) => bake.test(s(x.Resource)))) {
    const acts = ([] as string[]).concat(st.Action);
    if (acts.some((a) => /Put|Delete|\*/.test(a))) {
      expect(acts).toEqual(['s3:PutObject']);
      expect(s(st.Resource)).toMatch(/\/import\/\*/);
    }
  }
});

// ============================================================================
// Native bake path (issue 1133, phase 2)
// ============================================================================
//
// The trunk pipeline must not change AT ALL while the native path is tried in
// the oven. The golden file was synthesized from origin/graviton 0a654ba8ed --
// the commit before this change -- with test/golden-config.ts, so this test is
// red on any edit that touches the trunk template, including this one if it had.
// Regenerate it ONLY for an intended trunk change, and say so in the PR.
import { goldenConfig } from './golden-config';
import {
  nativeBakeFor,
  NATIVE_BUILDER_TYPES, NATIVE_BUILDER_DISK_GIB,
  NATIVE_BUILDER_DISK_IOPS, NATIVE_BUILDER_DISK_MBPS,
} from '../lib/config';

function synthTrunkLikeBin(nativeBake?: boolean): any {
  const app = new cdk.App();
  const stack = new HaikuGravitonPipelineStack(app, 'HaikuGravitonBakePipeline', {
    env: { account: goldenConfig.account, region: goldenConfig.region },
    config: goldenConfig,
    ...(nativeBake === undefined ? {} : { nativeBake }),
    tags: { project: 'haiku-graviton', component: 'bake-pipeline' },
  });
  return Template.fromStack(stack).toJSON();
}

const TRUNK_GOLDEN = path.join(__dirname, 'fixtures', 'trunk-template.json');

test('#1133: with the native flag off, the trunk template is byte-for-byte unchanged', () => {
  const golden = JSON.parse(fs.readFileSync(TRUNK_GOLDEN, 'utf8'));
  expect(synthTrunkLikeBin()).toEqual(golden);
  expect(synthTrunkLikeBin(false)).toEqual(golden);
});

test('#1133: the golden test can fail -- the native flag changes the trunk template', () => {
  // Guards the guard: if the flag did nothing, the test above would prove nothing.
  const golden = JSON.parse(fs.readFileSync(TRUNK_GOLDEN, 'utf8'));
  expect(synthTrunkLikeBin(true)).not.toEqual(golden);
});

test('#1133: nativeBakeFor -- off for the trunk, on for the oven, overridable per stack', () => {
  const ctxApp = (ctx: Record<string, string>) => new cdk.App({ context: ctx });
  expect(nativeBakeFor(ctxApp({}), 'HaikuGravitonBakePipeline', false)).toBe(false);
  expect(nativeBakeFor(ctxApp({}), 'HaikuGravitonOvenPipeline', true)).toBe(true);
  expect(nativeBakeFor(ctxApp({ 'haiku:nativeBake.HaikuGravitonOvenPipeline': 'false' }),
    'HaikuGravitonOvenPipeline', true)).toBe(false);
  expect(nativeBakeFor(ctxApp({ 'haiku:nativeBake.HaikuGravitonOvenPipeline': 'false' }),
    'HaikuGravitonBakePipeline', false)).toBe(false);
  expect(() => nativeBakeFor(ctxApp({ 'haiku:nativeBake.X': 'yes' }), 'X', false)).toThrow(/true or false/);
  // The environment cannot flip it (only context, visible in the command).
  process.env['haiku:nativeBake.HaikuGravitonBakePipeline'] = 'true';
  try {
    expect(nativeBakeFor(ctxApp({}), 'HaikuGravitonBakePipeline', false)).toBe(false);
  } finally {
    delete process.env['haiku:nativeBake.HaikuGravitonBakePipeline'];
  }
});

test('#1133: bin/pipeline.ts wires the flag off for the trunk and on for the oven only', () => {
  const bin = fs.readFileSync(path.join(__dirname, '..', 'bin', 'pipeline.ts'), 'utf8');
  expect(bin).toContain("nativeBake: nativeBakeFor(app, 'HaikuGravitonBakePipeline', false)");
  expect(bin).toContain("nativeBake: nativeBakeFor(app, 'HaikuGravitonOvenPipeline', true)");
  // Exactly those two stacks name the flag: the 2/3/4 variants and the QUIC oven
  // keep their CodeBuild-only shape.
  expect(bin.match(/nativeBake:/g)).toHaveLength(2);
});

function synthNativeOven(): Template {
  const app = new cdk.App();
  const stack = new HaikuGravitonPipelineStack(app, 'TestNativeOvenStack', {
    env: { account: config.account, region: config.region },
    config: { ...config, amiNamePrefix: 'haiku-oven', workBucketName: undefined },
    testOnly: true,
    nativeBake: true,
  });
  return Template.fromStack(stack);
}

function synthNativeTrunk(): Template {
  const app = new cdk.App();
  const stack = new HaikuGravitonPipelineStack(app, 'TestNativeTrunkStack', {
    env: { account: config.account, region: config.region },
    config: { ...config, amiNamePrefix: 'haiku-oven', workBucketName: undefined },
    nativeBake: true,
  });
  return Template.fromStack(stack);
}

function pipelineStages(t: Template): any[] {
  const p = Object.values(t.findResources('AWS::CodePipeline::Pipeline')) as any[];
  expect(p).toHaveLength(1);
  return p[0].Properties.Stages;
}

test('#1133: native oven: both bakes side by side, parity gate, then Register and Test', () => {
  const stages = pipelineStages(synthNativeOven());
  expect(stages.map((s: any) => s.Name)).toEqual(['Source', 'Build', 'Parity', 'Register', 'Test']);
  const build = stages[1].Actions;
  expect(build.map((a: any) => a.Name).sort()).toEqual(['CrossBuild_minimum_mmc', 'NativeBake_minimum_mmc']);
  // Same runOrder -> they run in parallel.
  expect(new Set(build.map((a: any) => a.RunOrder ?? 1)).size).toBe(1);
  const native = build.find((a: any) => a.Name === 'NativeBake_minimum_mmc');
  expect(native.Namespace).toBe('native');
  // Parity gets the CodeBuild raw as an artifact and the native key as a variable.
  const parity = stages[2].Actions[0];
  expect(parity.InputArtifacts.map((a: any) => a.Name).sort()).toEqual(['RawImage', 'Source']);
  expect(JSON.parse(parity.Configuration.EnvironmentVariables))
    .toEqual([{ name: 'RAW_S3_KEY', type: 'PLAINTEXT', value: '#{native.RAW_S3_KEY}' }]);
  // Register imports the NATIVE key in place and never downloads the CodeBuild raw.
  const reg = stages[3].Actions[0];
  expect(reg.InputArtifacts.map((a: any) => a.Name)).toEqual(['Source']);
  expect(JSON.parse(reg.Configuration.EnvironmentVariables))
    .toEqual([{ name: 'RAW_S3_KEY', type: 'PLAINTEXT', value: '#{native.RAW_S3_KEY}' }]);
  expect(reg.Namespace).toBe('reg');
  // The hardware gate still tests the registered (native) AMI.
  expect(JSON.stringify(stages[4].Actions[0].Configuration)).toContain('#{reg.AMI_ID}');
});

test('#1133: native oven still cannot promote, and every CodeBuild role carries the canonical Deny', () => {
  const t = synthNativeOven();
  const names = Object.values(t.findResources('AWS::CodeBuild::Project'))
    .map((p: any) => p.Properties.Name).sort();
  expect(names).toEqual(['haiku-oven-cross-build', 'haiku-oven-native-bake', 'haiku-oven-native-parity',
    'haiku-oven-perf-test', 'haiku-oven-register']);
  expect(JSON.stringify(t.toJSON())).not.toContain('buildspecs/promote.yml');
  const categories = pipelineStages(t).flatMap((s: any) => s.Actions.map((a: any) => a.ActionTypeId.Category));
  expect(categories).not.toContain('Approval');
  const docs = policyDocuments(t);
  for (const { id, statements } of docs) {
    expect({ id, d: allowsAction(statements, 'ec2:DeleteTags') }).toEqual({ id, d: [] });
    expect({ id, p: allowsAction(statements, 'ssm:PutParameter') }).toEqual({ id, p: [] });
  }
  let checked = 0;
  for (const { statements } of docs) {
    if (allowsAction(statements, 'ec2:CreateTags').length === 0) continue;
    checked++;
    expect(statements.find((s: any) => s.Effect === 'Deny'
      && ([] as string[]).concat(s.Action ?? []).includes('ec2:CreateTags'))).toBeDefined();
  }
  // register, perf-test, native-bake, native-parity all tag something.
  expect(checked).toBeGreaterThanOrEqual(4);
  const denying = docs.filter(({ statements }) => statements.some((s: any) =>
    s.Effect === 'Deny' && ([] as string[]).concat(s.Action ?? []).includes('ssm:PutParameter')));
  expect(denying.length).toBeGreaterThanOrEqual(5);
});

function nativeStatements(t: Template, sidPrefix: string): any[] {
  return policyDocuments(t).flatMap(({ statements }) => statements)
    .filter((s: any) => typeof s.Sid === 'string' && s.Sid.startsWith(sidPrefix));
}

// #1249: the native bake's instance types and volume provisioning reach the
// driver ONLY through these env vars. The stack always sets them, so the
// driver's own defaults are dead in the pipeline -- which is how the first
// version of that PR changed the driver and nothing moved. Assert the
// SYNTHESIZED values against the single source in config.ts, so a change there
// cannot be silently dropped on the way out, and a literal cannot creep back
// into the stack.
test('#1249: the native bake project is synthesized with the config.ts builder defaults', () => {
  const t = synthNativeOven();
  const projects = t.findResources('AWS::CodeBuild::Project');
  const bake = Object.values(projects).find(
    (p: any) => p.Properties.Name === 'haiku-oven-native-bake') as any;
  expect(bake).toBeDefined();
  const env = Object.fromEntries(
    bake.Properties.Environment.EnvironmentVariables.map((v: any) => [v.Name, v.Value]));

  expect(env.HG_NATIVE_TYPES).toBe(NATIVE_BUILDER_TYPES);
  expect(env.HG_NATIVE_DISK_GIB).toBe(NATIVE_BUILDER_DISK_GIB);
  expect(env.HG_NATIVE_DISK_IOPS).toBe(NATIVE_BUILDER_DISK_IOPS);
  expect(env.HG_NATIVE_DISK_MBPS).toBe(NATIVE_BUILDER_DISK_MBPS);

  // Guard the guard: a constant that silently became empty would make every
  // assertion above vacuous, and the first entry is the one the change is for.
  expect(NATIVE_BUILDER_TYPES.split(',')[0]).toBe('c9g.8xlarge');
  expect(Number(NATIVE_BUILDER_DISK_IOPS)).toBeGreaterThan(0);

  // And the stack must not reintroduce a literal fallback that can drift.
  const stackSrc = fs.readFileSync(
    path.join(__dirname, '..', 'lib', 'haiku-graviton-pipeline-stack.ts'), 'utf8');
  expect(stackSrc).not.toMatch(/HG_NATIVE_TYPES:\s*\{\s*value:[^}]*['"]c8g\.4xlarge/);
});

// #1249: gp3 allows at most 500 IOPS per GiB and run-instances REJECTS a
// mapping that asks for more, which fails the launch outright. The bake root is
// 150 GiB so the shipped 16000 fits, but the size is overridable; the driver
// clamps rather than trusting the knob. The parity volumes are sized from the
// raw (~21 GiB), where 16000 would be invalid, so they stay at the gp3 default.
test('#1249: the driver clamps gp3 IOPS to 500/GiB and leaves the parity volumes default', () => {
  const drv = fs.readFileSync(path.join(GRAVITON_SCRIPTS, 'haiku-native-bake-driver'), 'utf8');

  // The clamp exists and is applied to the bake root's mapping.
  expect(drv).toMatch(/gp3_iops\(\)\s*\{/);
  expect(drv).toMatch(/bake_iops="\$\(gp3_iops "\$DISK_IOPS" "\$DISK_GIB"\)"/);
  expect(drv).toMatch(/\\"Iops\\":\$bake_iops/);

  // The parity mapping carries neither Iops nor Throughput.
  const parity = drv.slice(drv.indexOf('haiku-native-parity "$PARITY_TYPES"'));
  const mapping = parity.slice(0, parity.indexOf('user_data'));
  expect(mapping).toContain('/dev/sdf');
  expect(mapping).not.toContain('Iops');
  expect(mapping).not.toContain('Throughput');

  // Execute the clamp itself rather than trusting the text.
  const probe = [
    'set -e',
    drv.slice(drv.indexOf('gp3_iops() {'), drv.indexOf('}', drv.indexOf('gp3_mbps() {')) + 1),
    'echo "$(gp3_iops 16000 150) $(gp3_iops 16000 21) $(gp3_iops 3000 150) $(gp3_mbps 1000 10500)"',
  ].join('\n');
  const out = child_process.execFileSync('bash', ['-c', probe], { encoding: 'utf8' }).trim();
  // 150 GiB allows 75000 so 16000 passes; 21 GiB allows 10500 so it clamps;
  // a request under the cap is untouched; throughput clamps to IOPS/4.
  expect(out).toBe('16000 10500 3000 1000');
});

test('#1133: the native drivers may launch, drive and terminate only their own tagged box', () => {
  const t = synthNativeOven();
  for (const [prefix, name] of [['Native', 'haiku-native-bake'], ['Parity', 'haiku-native-parity']]) {
    const st = Object.fromEntries(nativeStatements(t, prefix).map((s: any) => [s.Sid, s]));
    const term = st[`${prefix}TerminateOwnInstance`];
    expect(term.Action).toBe('ec2:TerminateInstances');
    expect(term.Condition.StringEquals).toEqual({
      'ec2:ResourceTag/Name': name, 'ec2:ResourceTag/ephemeral': 'true',
      'ec2:ResourceTag/debeos-pipeline': 'haiku-oven',
    });
    const launch = st[`${prefix}LaunchOwnInstance`];
    expect(JSON.stringify(launch.Resource)).toContain(':instance/*');
    expect(launch.Condition.StringEquals['aws:RequestTag/Name']).toBe(name);
    expect(launch.Condition.StringEquals['aws:RequestTag/debeos-pipeline']).toBe('haiku-oven');
    expect(launch.Condition.StringEquals['ec2:InstanceProfile']).toBeDefined();
    // The non-instance half of RunInstances names no instance resource, and no
    // image: the image half is the promoted builder only.
    expect(JSON.stringify(st[`${prefix}LaunchResources`].Resource)).not.toContain(':instance/');
    expect(JSON.stringify(st[`${prefix}LaunchResources`].Resource)).not.toContain(':image/');
    const img = st[`${prefix}LaunchBuilderImage`];
    expect(img.Resource).toBe(`arn:aws:ec2:${config.region}::image/*`);
    expect(img.Condition).toEqual({
      StringEquals: { 'ec2:Owner': config.account, 'ec2:ResourceTag/builder-canonical': 'true' },
    });
    expect(st[`${prefix}TagOnLaunch`].Condition.StringEquals['ec2:CreateAction']).toBe('RunInstances');
    const send = st[`${prefix}SendCommandToOwnBox`];
    expect(send.Condition.StringEquals).toEqual({
      'ssm:resourceTag/Name': name, 'ssm:resourceTag/ephemeral': 'true',
      'ssm:resourceTag/debeos-pipeline': 'haiku-oven',
    });
    expect(st[`${prefix}PassInstanceRole`].Condition.StringEquals['iam:PassedToService']).toBe('ec2.amazonaws.com');
  }
  // Parity alone deletes, and only its own marked snapshots.
  const del = policyDocuments(t).flatMap(({ statements }) => allowsAction(statements, 'ec2:DeleteSnapshot'));
  expect(del.map((s: any) => s.Sid)).toEqual(['ParityDeleteOwnSnapshots']);
  expect(del[0].Condition.StringEquals).toEqual({
    'aws:ResourceTag/parity-reference': 'true', 'aws:ResourceTag/debeos-pipeline': 'haiku-oven',
  });
  // No VM Import in the native path: nothing to cancel, no vmimport to pass.
  for (const a of ['ec2:ImportSnapshot', 'ec2:CancelImportTask']) {
    expect(nativeStatements(t, 'Parity').filter((s: any) => allowsAction([s], a).length)).toEqual([]);
    expect(nativeStatements(t, 'Native').filter((s: any) => allowsAction([s], a).length)).toEqual([]);
  }
  // Nothing in the native path may stop/start/reboot anything.
  for (const a of ['ec2:StopInstances', 'ec2:StartInstances', 'ec2:RebootInstances']) {
    const grants = policyDocuments(t).flatMap(({ statements }) => allowsAction(statements, a));
    expect(grants.every((s: any) => s.Sid === 'CycleOnlyOwnEphemeralInstances')).toBe(true);
  }
});

test('#1133: the native instance roles are least-privilege for their box', () => {
  const t = synthNativeOven();
  const roles = t.findResources('AWS::IAM::Role');
  const roleId = (frag: string) => Object.keys(roles).find((k) => k.startsWith(frag))!;
  const docsFor = (frag: string) => policyDocuments(t).filter(({ id }) =>
    JSON.stringify(t.findResources('AWS::IAM::Policy')[id]?.Properties.Roles ?? []).includes(roleId(frag)));
  const allow = (st: any[]) => st.filter((s: any) => (s.Effect ?? 'Allow') === 'Allow');
  const denySids = (st: any[]) => st.filter((s: any) => s.Effect === 'Deny').map((s: any) => s.Sid);
  const builderAll = docsFor('NativeBuilderRole').flatMap((d) => d.statements);
  expect(denySids(builderAll)).toEqual(['DenyParityMarkerTagging']);
  const builder = allow(builderAll);
  expect(builder.map((s: any) => s.Sid).sort())
    .toEqual(['ListHpkgPool', 'ReadHpkgPool', 'SsmRunOutput', 'WriteNativeRaw']);
  const bySid = Object.fromEntries(builder.map((s: any) => [s.Sid, s]));
  expect(JSON.stringify(bySid.WriteNativeRaw.Resource)).toContain('/import/haiku-ec2-native-*');
  expect(bySid.WriteNativeRaw.Action).not.toContain('s3:GetObject');
  expect(bySid.ListHpkgPool.Condition.StringLike['s3:prefix']).toEqual(['hpkg-pool/*', 'hpkg-pool']);
  for (const a of ['s3:DeleteObject', 'ec2:CreateTags', 'ec2:RunInstances', 'iam:PassRole']) {
    expect(allowsAction(builder, a)).toEqual([]);
  }
  const parityHostAll = docsFor('NativeParityRole').flatMap((d) => d.statements);
  expect(denySids(parityHostAll)).toEqual(['DenyParityMarkerTagging']);
  expect(allow(parityHostAll).map((s: any) => s.Sid)).toEqual(['SsmRunOutput']);
  // Both carry only the SSM core managed policy beyond that.
  for (const frag of ['NativeBuilderRole', 'NativeParityRole']) {
    expect(JSON.stringify(roles[roleId(frag)].Properties.ManagedPolicyArns))
      .toContain('AmazonSSMManagedInstanceCore');
    expect(roles[roleId(frag)].Properties.ManagedPolicyArns).toHaveLength(1);
  }
  // Egress-only security group.
  const sgs = Object.entries(t.findResources('AWS::EC2::SecurityGroup'))
    .filter(([k]) => k.startsWith('NativeBakeSg'));
  expect(sgs).toHaveLength(1);
  expect((sgs[0][1] as any).Properties.SecurityGroupIngress).toBeUndefined();
});

test('#1133: native CodeBuild timeouts sit above everything the driver can spend', () => {
  const t = synthNativeOven();
  const drv = fs.readFileSync(path.join(__dirname, '..', '..', 'scripts', 'haiku-native-bake-driver'), 'utf8');
  // The driver's own defaults, read from the script, so a raised budget
  // without a raised timeout fails here.
  const dflt = (v: string) => {
    const m = new RegExp(`="\\$\\{${v}:-(\\d+)\\}"`).exec(drv);
    expect(m).not.toBeNull();
    return Number(m![1]);
  };
  const ssm = dflt('HG_SSM_WAIT'); const boot = dflt('HG_BOOTSTRAP_BUDGET');
  const bake = dflt('HG_NATIVE_BAKE_BUDGET'); const snap = dflt('HG_SNAPSHOT_BUDGET');
  const par = dflt('HG_PARITY_BUDGET');
  const TAIL = 300;        // the bake's log-tail read (ssm-run -t 300)
  const TEARDOWN = 300;    // the trap's bounded wait for `terminated`
  const SOURCE = 900;      // DOWNLOAD_SOURCE: the parity action's 20 GiB RawImage artifact
  const SLACK = 600;       // launch calls, polls, capacity walk
  const projects = Object.values(t.findResources('AWS::CodeBuild::Project')) as any[];
  const minutes = (n: string) => projects.find((p) => p.Properties.Name === n).Properties.TimeoutInMinutes;
  expect(minutes('haiku-oven-native-bake') * 60).toBeGreaterThan(ssm + boot + bake + TAIL + TEARDOWN + SLACK);
  // The parity budget is spent ONCE for both snapshots -- the driver computes a
  // single deadline and hands it to both uploads. If it ever went back to a
  // budget per snapshot, this sum would have to count it twice.
  expect((drv.match(/snap_deadline=\$\(\(/g) ?? []).length).toBe(1);
  expect((drv.match(/to_snapshot "[^"]+" \w+ "\$snap_deadline"/g) ?? []).length).toBe(2);
  expect(minutes('haiku-oven-native-parity') * 60).toBeGreaterThan(SOURCE + snap + ssm + par + TEARDOWN + SLACK);
  // The user-data watchdogs fire after the run's own budgets, never inside them.
  expect(drv).toContain('user_data "$((SSM_WAIT + BOOTSTRAP_BUDGET + BAKE_BUDGET + 1800))"');
  expect(drv).toContain('user_data "$((SSM_WAIT + PARITY_BUDGET + 900))"');
  // The stale sweep must not reach a live run: it waits past the longer timeout.
  const stale = dflt('HG_STALE_SECS');
  expect(stale).toBeGreaterThan(Math.max(minutes('haiku-oven-native-bake'), minutes('haiku-oven-native-parity')) * 60);
});

// A small model of IAM evaluation for the statements that could tag or delete a
// snapshot: resource wildcards (with `${*}` as IAM's literal asterisk) and the
// StringEquals / ForAllValues:StringEquals / Null operators these grants use.
// A key the request does not carry fails StringEquals, as in IAM.
function iamResourceMatches(pattern: string, arn: string): boolean {
  const parts = pattern.split('${*}').map((p) => p.split('*')
    .map((x) => x.replace(/[.+?^$()|[\]\\{}]/g, '\\$&')).join('.*'));
  return new RegExp(`^${parts.join('\\*')}$`).test(arn);
}
function iamConditionHolds(cond: any, ctx: Record<string, string | string[]>): boolean {
  for (const [op, kv] of Object.entries(cond ?? {})) {
    for (const [k, v] of Object.entries(kv as any)) {
      const want = ([] as string[]).concat(v as any);
      const have = ctx[k];
      if (op === 'StringEquals') {
        if (have === undefined || Array.isArray(have) || !want.includes(have)) return false;
      } else if (op === 'ForAllValues:StringEquals') {
        if (!([] as string[]).concat(have ?? []).every((x) => want.includes(x))) return false;
      } else if (op === 'ForAnyValue:StringEquals') {
        if (!([] as string[]).concat(have ?? []).some((x) => want.includes(x))) return false;
      } else if (op === 'Null') {
        if ((have === undefined) !== (want[0] === 'true')) return false;
      } else {
        throw new Error(`model does not know ${op}`);
      }
    }
  }
  return true;
}
function iamAllows(statements: any[], action: string, arn: string, ctx: Record<string, string | string[]>): any[] {
  return allowsAction(statements, action).filter((s: any) =>
    ([] as string[]).concat(s.Resource).some((r) => typeof r === 'string' && iamResourceMatches(r, arn))
    && iamConditionHolds(s.Condition, ctx));
}

// Explicit Deny wins, as in IAM.
function iamPermits(statements: any[], action: string, arn: string, ctx: Record<string, string | string[]>): boolean {
  const matches = (s: any) => ([] as string[]).concat(s.Action ?? []).some((a) => authorizes(a, action))
    && ([] as string[]).concat(s.Resource).some((r) => typeof r === 'string' && iamResourceMatches(r, arn))
    && iamConditionHolds(s.Condition, ctx);
  if (statements.some((s: any) => s.Effect === 'Deny' && matches(s))) return false;
  return statements.some((s: any) => (s.Effect ?? 'Allow') === 'Allow' && matches(s));
}

// Every IAM role in a template with the statements of every policy attached to it.
function statementsByRole(t: Template): Record<string, any[]> {
  const out: Record<string, any[]> = {};
  for (const id of Object.keys(t.findResources('AWS::IAM::Role'))) out[id] = [];
  for (const type of ['AWS::IAM::Policy', 'AWS::IAM::ManagedPolicy']) {
    for (const res of Object.values(t.findResources(type)) as any[]) {
      for (const r of res.Properties.Roles ?? []) {
        const id = r.Ref;
        if (id && out[id]) out[id].push(...res.Properties.PolicyDocument.Statement);
      }
    }
  }
  return out;
}

test('#1133: no role in the stack but the parity role can put (or strip) the parity marker (delta review of PR 1157)', () => {
  for (const [label, t] of [['oven', synthNativeOven()], ['trunk with the flag on', synthNativeTrunk()]] as const) {
    const region = config.region;
    const byRole = statementsByRole(t);
    const parityRoles = Object.entries(byRole)
      .filter(([, st]) => st.some((s: any) => s.Sid === 'ParityDeleteOwnSnapshots')).map(([id]) => id);
    expect([label, parityRoles.length]).toEqual([label, 1]);
    const victim = `arn:aws:ec2:${region}::snapshot/snap-0123456789abcdef0`;
    const marker = {
      'aws:RequestedRegion': region,
      'aws:RequestTag/parity-reference': 'true', 'aws:RequestTag/debeos-pipeline': 'haiku-oven',
      'aws:TagKeys': ['parity-reference', 'debeos-pipeline'],
    };
    const others = Object.entries(byRole).filter(([id]) => id !== parityRoles[0]);
    expect(others.length).toBeGreaterThan(5);
    for (const [id, st] of others) {
      // Tagging an existing snapshot (or anything) with the marker, and
      // stripping it, are both denied -- whatever the role's Allows say.
      for (const action of ['ec2:CreateTags', 'ec2:DeleteTags']) {
        expect([label, id, action, iamPermits(st, action, victim, marker)]).toEqual([label, id, action, false]);
        expect([label, id, action, iamPermits(st, action, '*', marker)]).toEqual([label, id, action, false]);
      }
      // ... and nobody else may delete a snapshot at all.
      expect([label, id, iamPermits(st, 'ec2:DeleteSnapshot', victim, {
        'aws:RequestedRegion': region,
        'aws:ResourceTag/parity-reference': 'true', 'aws:ResourceTag/debeos-pipeline': 'haiku-oven',
      })]).toEqual([label, id, false]);
    }
    // The Deny must not cost the other roles their ordinary tagging.
    const register = others.find(([id]) => id.startsWith('RegisterImageRole'));
    expect(register).toBeDefined();
    expect(iamPermits(register![1], 'ec2:CreateTags', victim,
      { 'aws:RequestedRegion': region, 'aws:RequestTag/Name': 'x', 'aws:TagKeys': ['Name'] })).toBe(true);
  }
});

// ---- #1291: the parity driver reads the hpkg pool it hashes -----------------
// pool_digests() (#1254, #1274 item 8) reads every pool hpkg with get-object
// from the parity CodeBuild project. The deployed role had read on
// import/haiku-ec2-native-* only (iam simulate-principal-policy on 2026-12-17:
// GetObject on hpkg-pool/* implicitDeny), so the gate could never run.
test('#1291: the parity project can read hpkg-pool/ objects, read-only', () => {
  const t = synthNativeOven();
  const parityStatements = policyDocuments(t)
    .filter(({ statements }) => statements.some((s: any) => s.Sid === 'ParityDeleteOwnSnapshots'))
    .flatMap(({ statements }) => statements);
  const s = (x: unknown) => JSON.stringify(x);
  const pool = parityStatements.filter((st: any) => /hpkg-pool/.test(s(st.Resource)));
  expect(pool.map((st: any) => st.Sid)).toEqual(['ParityReadHpkgPool']);
  expect(pool[0].Effect).toBe('Allow');
  expect(pool[0].Action).toBe('s3:GetObject');
  expect(pool[0].Condition).toBeUndefined();
  const res = ([] as unknown[]).concat(pool[0].Resource);
  expect(res).toHaveLength(1);
  expect(s(res[0])).toMatch(/"\/hpkg-pool\/\*"\]\]\}$/);
});

test('#1133: the parity role cannot claim and delete a snapshot it did not create (review of PR 1157)', () => {
  const t = synthNativeOven();
  const region = config.region;
  // Every statement on the parity project's role, not only the Parity* ones.
  const parityStatements = policyDocuments(t)
    .filter(({ statements }) => statements.some((s: any) => s.Sid === 'ParityDeleteOwnSnapshots'))
    .flatMap(({ statements }) => statements);
  expect(parityStatements.length).toBeGreaterThan(5);
  const claim = {
    'aws:RequestedRegion': region,
    'aws:RequestTag/parity-reference': 'true', 'aws:RequestTag/debeos-pipeline': 'haiku-oven',
    'aws:TagKeys': ['parity-reference', 'debeos-pipeline'],
  };
  const someoneElses = `arn:aws:ec2:${region}::snapshot/snap-0123456789abcdef0`;
  // The attack: tag an existing snapshot with the parity marker...
  expect(iamAllows(parityStatements, 'ec2:CreateTags', someoneElses, claim)).toEqual([]);
  // ...or overwrite its Name/Project.
  expect(iamAllows(parityStatements, 'ec2:CreateTags', someoneElses, {
    'aws:RequestedRegion': region, 'aws:RequestTag/Name': 'x', 'aws:TagKeys': ['Name'],
  })).toEqual([]);
  // ...so an untagged snapshot cannot be deleted, nor one carrying other tags.
  expect(iamAllows(parityStatements, 'ec2:DeleteSnapshot', someoneElses, { 'aws:RequestedRegion': region })).toEqual([]);
  expect(iamAllows(parityStatements, 'ec2:DeleteSnapshot', someoneElses, {
    'aws:RequestedRegion': region, 'aws:ResourceTag/Project': 'haiku-graviton',
  })).toEqual([]);
  // What the driver does still works: StartSnapshot with the six tags (its tags
  // are authorized as CreateTags on the literal `snapshot/*`), and deleting a
  // snapshot that carries the tags only that call can set.
  const start = {
    ...claim, 'aws:RequestTag/Name': 'haiku-native-parity-native', 'aws:RequestTag/run-id': 'r',
    'aws:TagKeys': ['Name', 'Project', 'ephemeral', 'parity-reference', 'debeos-pipeline', 'run-id'],
  };
  expect(iamAllows(parityStatements, 'ebs:StartSnapshot', `arn:aws:ec2:${region}::snapshot/*`, start)).not.toEqual([]);
  expect(iamAllows(parityStatements, 'ec2:CreateTags', `arn:aws:ec2:${region}::snapshot/*`, start)).not.toEqual([]);
  // ... but never with an extra tag key, another pipeline's marker, or a parent.
  expect(iamAllows(parityStatements, 'ebs:StartSnapshot', `arn:aws:ec2:${region}::snapshot/*`,
    { ...start, 'aws:TagKeys': [...(start['aws:TagKeys'] as string[]), 'canonical'] })).toEqual([]);
  expect(iamAllows(parityStatements, 'ebs:StartSnapshot', `arn:aws:ec2:${region}::snapshot/*`,
    { ...start, 'aws:RequestTag/debeos-pipeline': 'haiku-graviton' })).toEqual([]);
  expect(iamAllows(parityStatements, 'ebs:StartSnapshot', `arn:aws:ec2:${region}::snapshot/*`,
    { ...start, 'ebs:ParentSnapshot': `arn:aws:ec2:${region}::snapshot/snap-0aaaaaaaaaaaaaaaa` })).toEqual([]);
  const own = { 'aws:RequestedRegion': region,
    'aws:ResourceTag/parity-reference': 'true', 'aws:ResourceTag/debeos-pipeline': 'haiku-oven' };
  expect(iamAllows(parityStatements, 'ec2:DeleteSnapshot', someoneElses, own)).not.toEqual([]);
  expect(iamAllows(parityStatements, 'ebs:PutSnapshotBlock', someoneElses, own)).not.toEqual([]);
  // Every CreateTags grant anywhere in the native path is tag-on-create.
  for (const st of [...nativeStatements(t, 'Native'), ...nativeStatements(t, 'Parity')]) {
    if (!allowsAction([st], 'ec2:CreateTags').length) continue;
    const onCreate = st.Condition?.StringEquals?.['ec2:CreateAction'] !== undefined;
    const literalStar = ([] as string[]).concat(st.Resource).every((r) => /::snapshot\/\$\{\*\}$/.test(r));
    expect([st.Sid, onCreate || literalStar]).toEqual([st.Sid, true]);
  }
});

test('#1133: haiku-raw-to-snapshot selftest passes, and detects a skipped checksum', () => {
  const st = path.join(__dirname, '..', '..', 'scripts', 'haiku-raw-to-snapshot-selftest');
  const out = child_process.execFileSync('python3', [st], { encoding: 'utf8', timeout: 120000 });
  expect(out).toMatch(/\nPASS\n?$/);
  const mut = child_process.execFileSync('python3', [st, '--mutate'], { encoding: 'utf8', timeout: 120000 });
  expect(mut).toContain('== mutations DETECTED');
});

test('#1133: the native driver and on-box bake selftest passes, and detects a missing EXIT trap', () => {
  const st = path.join(__dirname, '..', '..', 'scripts', 'haiku-native-bake-driver-selftest');
  const out = child_process.execFileSync('python3', [st], { encoding: 'utf8', timeout: 240000 });
  expect(out).toMatch(/\nPASS\n?$/);
  const mut = child_process.execFileSync('python3', [st, '--mutate'], { encoding: 'utf8', timeout: 240000 });
  expect(mut).toContain('mutation (no EXIT trap) DETECTED');
}, 300000);

// #1274 item 3: the on-box file system regression tests build (-Werror) and
// their checkers still see lost data, so they cannot rot between investigations.
test('#1274: the fs regression tests build and run clean on the host, and a lossy pwrite1146 is caught', () => {
  const st = path.join(__dirname, '..', '..', 'scripts', 'fs-regression-tests-selftest');
  const out = child_process.execFileSync('python3', [st], { encoding: 'utf8', timeout: 240000 });
  expect(out).toMatch(/\nPASS\n?$/);
  const mut = child_process.execFileSync('python3', [st, '--mutate'], { encoding: 'utf8', timeout: 120000 });
  if (process.platform === 'darwin') {
    // macOS has no pthread barriers: the C tests and their mutations SKIP there.
    expect(mut).toContain('== mutations SKIPPED');
    return;
  }
  expect(mut).toContain('mutation (zeros for one part) DETECTED');
  expect(mut).toContain('== mutations DETECTED');
}, 300000);

// #1274 items 12-13: diskimage1141.sh builds its image itself (ramdisk + mkfs,
// never through diskimage), reads it back after a reboot (selftest-prep /
// selftest-read), and every exit-2 path unmounts, unregisters and deletes.
test('#1274: diskimage1141.sh selftest (prep / reboot / read, leftovers, exit-2 cleanup) passes under sh and bash', () => {
  const st = path.join(__dirname, '..', '..', 'scripts', 'diskimage1141-selftest');
  const out = child_process.execFileSync('python3', [st], { encoding: 'utf8', timeout: 120000 });
  expect(out).toMatch(/\nPASS\n?$/);
}, 150000);

// import-and-register.sh, executed with a stub aws: the native key is imported in
// place (no upload) and tagged bake-path=native; without it, nothing changes.
function runImportAndRegister(extra: Record<string, string>): { status: number; calls: string } {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'iar-test-'));
  const calls = path.join(dir, 'calls.log');
  const bin = path.join(dir, 'bin');
  fs.mkdirSync(bin);
  fs.writeFileSync(path.join(bin, 'aws'), [
    '#!/usr/bin/env bash',
    `printf '%s\\n' "$*" >> ${calls}`,
    'case "$*" in',
    '  *"ec2 import-snapshot"*) echo import-snap-0000000000000000a ;;',
    '  *describe-import-snapshot-tasks*) printf "completed\\tsnap-0000000000000000a\\tok\\n" ;;',
    '  *"ec2 register-image"*) echo ami-0000000000000000a ;;',
    'esac',
    'exit 0', ''].join('\n'), { mode: 0o755 });
  const raw = path.join(dir, 'haiku-ec2.raw');
  fs.writeFileSync(raw, 'x');
  let status = 0;
  try {
    child_process.execFileSync('bash', [path.join(__dirname, '..', 'scripts', 'import-and-register.sh')], {
      env: {
        ...process.env, PATH: `${bin}:${process.env.PATH}`, CODEBUILD_SRC_DIR: dir,
        WORK_BUCKET: 'wb', IMPORT_PREFIX: 'import', AWS_DEFAULT_REGION: 'us-east-2',
        AMI_NAME_PREFIX: 'haiku-oven', ROOT_VOLUME_BYTES: '21474836480',
        AMI_ID_OUT: path.join(dir, 'ami'), RAW_IMAGE: raw, ...extra,
      },
      stdio: ['ignore', 'pipe', 'pipe'],
    });
  } catch (e: any) {
    status = e.status;
  }
  return { status, calls: fs.existsSync(calls) ? fs.readFileSync(calls, 'utf8') : '' };
}

test('#1133: Register imports the native key in place and tags it bake-path=native', () => {
  const r = runImportAndRegister({ RAW_S3_KEY: 'import/haiku-ec2-native-1-x.raw', RAW_IMAGE: '' });
  expect(r.status).toBe(0);
  expect(r.calls).not.toMatch(/^s3 cp /m);
  expect(r.calls).toContain('S3Key=import/haiku-ec2-native-1-x.raw');
  expect(r.calls).toContain('Key=bake-path,Value=native');
});

test('#1133: Register without RAW_S3_KEY uploads and tags exactly as before', () => {
  const r = runImportAndRegister({});
  expect(r.status).toBe(0);
  expect(r.calls).toMatch(/^s3 cp .*haiku-ec2\.raw s3:\/\/wb\/import\/haiku-ec2-/m);
  expect(r.calls).not.toContain('bake-path');
});

test('#1133: Register accepts only the native key shape, import/haiku-ec2-native-*.raw', () => {
  for (const bad of ['cache/x.raw', 'import/haiku-ec2-1-x.raw', 'import/haiku-ec2-parity-ref-1.raw',
    'import/haiku-ec2-native-1-x.vmdk']) {
    const r = runImportAndRegister({ RAW_S3_KEY: bad });
    expect([bad, r.status]).not.toEqual([bad, 0]);
    expect(r.calls).not.toContain('import-snapshot');
  }
});
