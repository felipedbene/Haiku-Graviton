#!/usr/bin/env bash
# pvre.sh <iid> <prefix>: start associations once, wait, record status, compliance, inventory, ManageAgent status
I=$1; P=$2; export AWS_REGION=us-east-2
A="bdd14515-575f-463a-b45a-aa74ce828157 16d79f59-3367-4c02-b920-45405a8608d7"
{ echo "## $(date -u +%FT%TZ) start-associations-once"; aws ssm start-associations-once --association-ids $A; echo rc=$?; } > ${P}_start-associations.log
for i in $(seq 1 40); do sleep 15; s=$(aws ssm describe-instance-associations-status --instance-id $I --query 'InstanceAssociationStatusInfos[].[AssociationId,Status,ExecutionDate]' --output text); n=$(echo "$s" | awk -v t="$(date -u -d '-15 min' +%FT%T)" '$2=="Success"' | wc -l); [ "$n" -ge 2 ] && echo "$s" | grep -q "$(date -u +%Y-%m-%dT%H)" && break; done
{ echo "## $(date -u +%FT%TZ) describe-instance-associations-status"; aws ssm describe-instance-associations-status --instance-id $I --output json; } > ${P}_associations.log
sleep 60
{ echo "## $(date -u +%FT%TZ) list-compliance-items Association"; aws ssm list-compliance-items --resource-ids $I --resource-types ManagedInstance --filters Key=ComplianceType,Values=Association --query 'ComplianceItems[].[Id,Title,Status,ExecutionSummary.ExecutionTime]' --output text; echo "## resource compliance summary"; aws ssm list-resource-compliance-summaries --filters Key=InstanceId,Values=$I --query 'ResourceComplianceSummaryItems[].[ComplianceType,Status,CompliantSummary.CompliantCount,NonCompliantSummary.NonCompliantCount]' --output text; } > ${P}_compliance.log
aws ssm list-inventory-entries --instance-id $I --type-name AWS:Application --output json > ${P}_AWS-Application.json 2>&1
python3 - ${P}_AWS-Application.json <<'PY'
import json,sys,subprocess
d=json.load(open(sys.argv[1])); ents=d.get('Entries',[]); tok=d.get('NextToken')
while tok:
    r=json.loads(subprocess.check_output(['aws','ssm','list-inventory-entries','--instance-id',d['InstanceId'],'--type-name','AWS:Application','--next-token',tok,'--output','json'])); ents+=r.get('Entries',[]); tok=r.get('NextToken')
d['Entries']=ents; d.pop('NextToken',None); json.dump(d,open(sys.argv[1],'w'),indent=1)
PY
cid=$(aws ssm send-command --instance-ids $I --document-name AmazonCloudWatch-ManageAgent --parameters action=status --query Command.CommandId --output text)
sleep 45
{ echo "## $(date -u +%FT%TZ) AmazonCloudWatch-ManageAgent action=status command $cid"; aws ssm list-command-invocations --command-id $cid --details --output json; } > ${P}_manageagent-status.log
echo "assoc:"; aws ssm describe-instance-associations-status --instance-id $I --query 'InstanceAssociationStatusInfos[].[Name,Status,ExecutionDate,ExecutionSummary]' --output text
cat ${P}_compliance.log
python3 -c "import json;d=json.load(open('${P}_AWS-Application.json'));e=d['Entries'];print('AWS:Application entries',len(e));print([x for x in e if 'ssm' in x.get('Name','')])"
python3 -c "import json;d=json.load(open('${P}_manageagent-status.log'.replace('.log','.log')).read().split('\n',1)[1]) if False else None" 2>/dev/null
sed -n '2,$p' ${P}_manageagent-status.log | python3 -c "import json,sys;d=json.load(sys.stdin);[print(p['Name'],p.get('Status'),p.get('ResponseCode'),(p.get('Output') or '')[:200].replace(chr(10),' | ')) for c in d['CommandInvocations'] for p in c['CommandPlugins']]"
