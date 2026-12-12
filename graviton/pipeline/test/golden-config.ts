import { HaikuPipelineConfig } from '../lib/config';

// Synthetic config for the trunk-template golden test (#1133). Obviously-fake
// ids, the same style as pipeline.test.ts; the account id is not in this tree.
// Changing ANY value here invalidates test/fixtures/trunk-template.json.
const ACCOUNT = '000000000000';
export const goldenConfig: HaikuPipelineConfig = {
  account: ACCOUNT,
  region: 'us-east-2',
  repoOwner: 'test-owner',
  repoName: 'Haiku-Graviton',
  branch: 'graviton',
  connectionArn: `arn:aws:codeconnections:us-east-2:${ACCOUNT}:connection/00000000-0000-0000-0000-000000000000`,
  buildtoolsRepo: 'https://github.com/felipedbene/buildtools.git',
  buildtoolsBranch: 'master',
  haikuOnEc2Repo: 'https://github.com/felipedbene/haiku-on-ec2.git',
  haikuOnEc2Branch: 'main',
  buildComputeType: 'BUILD_GENERAL1_2XLARGE',
  registerComputeType: 'BUILD_GENERAL1_LARGE',
  buildImage: 'public.ecr.aws/ubuntu/ubuntu:24.04',
  haikuRevision: 'hrev59996',
  amiNamePrefix: 'haiku-graviton',
  rootVolumeBytes: '21474836480',
  workBucketName: undefined,
  ssmOutBucketName: `haiku-graviton-${ACCOUNT}-us-east-2`,
  publishBucketName: `haiku-graviton-hpkg-${ACCOUNT}-us-east-2`,
  repoRegion: 'us-east-2',
  builderAmiParam: '/haiku-graviton/builder-ami-id',
  canonicalAmiParam: '/haiku-graviton/canonical-ami-id',
  peerAmiParam: '/aws/service/canonical/ubuntu/server/24.04/stable/current/arm64/hvm/ebs-gp3/ami-id',
  testVpcName: 'DebeosOpsStack/BuildVpc',
  testSubnetId: '',
  testSecurityGroupId: '',
  testInstanceType: 'c7g.large',
  testKeyName: 'haiku-uaf-ed25519',
  minReceiveMbps: '3000',
  minTransmitMbps: '2000',
};
