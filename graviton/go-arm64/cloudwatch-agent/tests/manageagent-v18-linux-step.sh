 #!/bin/sh
# AmazonCloudWatch-ManageAgent, document version 18, step ControlCloudWatchAgentLinux
# (precondition platformType Linux), runCommand verbatim. Fetched 2026-12-16 with
#   aws ssm get-document --region us-east-2 --name AmazonCloudWatch-ManageAgent
# haiku-cwagent-selftest runs it against amazon-cloudwatch-agent-ctl, with the
# {{param}} placeholders filled from SSM_* the way SSM does, and the ctl path
# rewritten to the test's copy. It is a fixture, not shipped.
 if [ -z "${SSM_action}" ]; then export SSM_action="{{action}}"; fi
 if [ -z "${SSM_mode}" ]; then export SSM_mode="{{mode}}"; fi
 if [ -z "${SSM_optionalConfigurationSource}" ]; then export SSM_optionalConfigurationSource="{{optionalConfigurationSource}}"; fi
 if [ -z "${SSM_optionalConfigurationLocation}" ]; then export SSM_optionalConfigurationLocation="{{optionalConfigurationLocation}}"; fi
 if [ -z "${SSM_optionalRestart}" ]; then export SSM_optionalRestart="{{optionalRestart}}"; fi
 if [ -z "${SSM_optionalEnvironmentVariable}" ]; then export SSM_optionalEnvironmentVariable="{{optionalEnvironmentVariable}}"; fi
 set -e
 set -u
 cmd='/opt/aws/amazon-cloudwatch-agent/bin/amazon-cloudwatch-agent-ctl'
 if [ ! -x "${cmd}" ]; then
     echo 'CloudWatch Agent not installed.  Please install it using the AWS-ConfigureAWSPackage SSM Document.'
 exit 1
 fi
 action="${SSM_action}"
 if [ "${action}" = "set-env" ]; then
     if [ -z "${SSM_optionalEnvironmentVariable}" ]; then
         echo 'optionalEnvironmentVariable must be specified for the set-env action'
         exit 1
     fi
     "${cmd}" -a set-env -e "${SSM_optionalEnvironmentVariable}"
     exit $?
 fi
 # Handle multi-config merge for configure action
 configlocation="${SSM_optionalConfigurationLocation}"
 if [ "${action}" = "configure" ] && [ "${SSM_optionalConfigurationSource}" = "ssm" ] && echo "${configlocation}" | grep -q ","; then
     echo "Merging multiple configurations: ${configlocation}"
     first=true
     for config in $(echo "${configlocation}" | tr "," " "); do
         if [ "${first}" = "true" ]; then
             action="fetch-config"
             echo "Fetching base config: ${config}"
             first=false
         else
             action="append-config"
             echo "Appending config: ${config}"
         fi
         ${cmd} -a ${action} -m ${SSM_mode} -c ssm:${config}
     done
     if [ "${SSM_optionalRestart}" = "yes" ]; then
         echo "Restarting CloudWatch Agent..."
         ${cmd} -a stop -m ${SSM_mode}
         ${cmd} -a start -m ${SSM_mode}
     fi
     echo "Successfully merged all configurations"
     exit 0
 fi
 # Map action names to agent commands
 if [ "${action}" = 'configure' ]; then
     action='fetch-config'
 elif [ "${action}" = 'configure (append)' ]; then
     action='append-config'
 elif [ "${action}" = 'configure (remove)' ]; then
     action='remove-config'
 fi
 if [ "${action}" = 'fetch-config' ] || [ "${action}" = 'append-config' ] || [ "${action}" = 'remove-config' ]; then
     cwaconfig="${SSM_optionalConfigurationLocation}"
     if [ "${SSM_optionalConfigurationSource}" = 'ssm' ]; then
         if [ -n "${cwaconfig}" ]; then
             cwaconfig="ssm:${cwaconfig}"
         fi
     else
         cwaconfig="${SSM_optionalConfigurationSource}"
     fi
     if [ -z "${cwaconfig}" ]; then
         echo 'AmazonCloudWatchAgent config should be specified'
         exit 1
     fi
     cmd="${cmd} -c ${cwaconfig}"
     if [ "${cwaconfig}" = 'all' ] && [ "${action}" != 'remove-config' ]; then
         echo 'Configuration location "all" can only be applied with action "remove-config"'
         exit 1
     fi
     if [ "${SSM_optionalRestart}" = 'yes' ]; then
         cmd="${cmd} -s"
     fi
 fi
 cmd="${cmd} -a ${action} -m ${SSM_mode}"
 if [ "${action}" = 'status-with-workloads' ]; then
     if ! output=$(${cmd} 2>&1); then
         cmd=$(echo "${cmd}" | sed 's/status-with-workloads/status/')
         ${cmd}
     else
         echo "${output}"
     fi
 else
     ${cmd}
 fi
