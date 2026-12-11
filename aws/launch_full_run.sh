#!/bin/bash
# ==========================================================================
#  Orchestrator for the full PLOSHA-RMFR Exp1-6 run on AWS.
#  Runs from Git Bash on Windows or any Linux/macOS shell with the AWS CLI,
#  ssh, scp, git and curl.
#
#  Instances (us-east-2, c6a.4xlarge, Ubuntu 24.04, tag Project=plosha-snp-full):
#    A  --cpu-options AmdSevSnp=enabled   MODE=snp     (the paper's platform)
#    B  same type without SEV-SNP         MODE=native  (native reference)
#  Both use --instance-initiated-shutdown-behavior terminate and a hard
#  lifetime cap (MAX_HOURS), so a forgotten instance terminates itself.
#
#  Subcommands:
#    launch --go [--commit SHA] [--max-hours N] [--epochs N] [--parallel MODE]
#        Create the SG (SSH from this machine's IP only), launch A and B with
#        aws/user_data.sh.tmpl, copy the code as a git bundle at SHA (default
#        HEAD). Refuses without --go.
#    collect
#        Poll both instances over SSH every POLL_SEC seconds. When an instance
#        raises its DONE marker, pull results.tgz. When both are in, run
#        aws/verify_full_run.sh on A (it has snpguest), pull the verification
#        log, release both instances (they power off = terminate) and delete
#        the SG. Exit status = verification result.
#    status
#        Show the tagged instances and, over SSH, each one's progress.
#    cleanup
#        Terminate every instance tagged Project=plosha-snp-full and delete
#        the SG. Does not ask; safe to run at any time.
#
#  Env (defaults): AWS_REGION=us-east-2 KEY_NAME=plosha-snp
#    KEY_FILE=~/.ssh/plosha-snp.pem AMI=ami-05ae021d2a6f8d5a2
#    INSTANCE_TYPE=c6a.4xlarge POLL_SEC=300
#    STATE_DIR=<repo>/logs/aws_full_run (git-ignored)
# ==========================================================================
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
AWS_REGION="${AWS_REGION:-us-east-2}"
KEY_NAME="${KEY_NAME:-plosha-snp}"
KEY_FILE="${KEY_FILE:-$HOME/.ssh/plosha-snp.pem}"
AMI="${AMI:-ami-05ae021d2a6f8d5a2}"
INSTANCE_TYPE="${INSTANCE_TYPE:-c6a.4xlarge}"
POLL_SEC="${POLL_SEC:-300}"
STATE_DIR="${STATE_DIR:-$REPO/logs/aws_full_run}"
TAG_KEY=Project
TAG_VALUE=plosha-snp-full
SG_NAME=plosha-snp-full-sg

die() { echo "ERROR: $*" >&2; exit 1; }
log() { echo "$(date -u +%FT%TZ) $*"; }
awsr() { aws --region "$AWS_REGION" "$@"; }

# Windows AWS CLI under Git Bash needs a Windows path in file:// URLs.
fileurl() {
  if command -v cygpath >/dev/null 2>&1; then echo "file://$(cygpath -m "$1")"
  else echo "file://$1"; fi
}

SSH_OPTS=(-i "$KEY_FILE" -o StrictHostKeyChecking=accept-new
          -o "UserKnownHostsFile=$STATE_DIR/known_hosts"
          -o ConnectTimeout=15 -o BatchMode=yes -o ServerAliveInterval=30)
rssh() { local ip=$1; shift; ssh "${SSH_OPTS[@]}" "ubuntu@$ip" "$@"; }
rscp() { scp -q "${SSH_OPTS[@]}" "$@"; }

state_get() { cat "$STATE_DIR/$1" 2>/dev/null || true; }
state_set() { mkdir -p "$STATE_DIR"; echo "$2" > "$STATE_DIR/$1"; }

live_instances() {
  awsr ec2 describe-instances \
    --filters "Name=tag:$TAG_KEY,Values=$TAG_VALUE" \
              "Name=instance-state-name,Values=pending,running,stopping,stopped,shutting-down" \
    --query "Reservations[].Instances[].InstanceId" --output text
}

ip_of() {
  awsr ec2 describe-instances --instance-ids "$1" \
    --query "Reservations[0].Instances[0].PublicIpAddress" --output text
}

state_of() {
  awsr ec2 describe-instances --instance-ids "$1" \
    --query "Reservations[0].Instances[0].State.Name" --output text 2>/dev/null || echo unknown
}

render_user_data() {  # role mode commit max_min epochs parallel out
  sed -e "s|__ROLE__|$1|" -e "s|__MODE__|$2|" -e "s|__COMMIT__|$3|" \
      -e "s|__MAX_MIN__|$4|" -e "s|__EPOCHS__|$5|" -e "s|__PARALLEL_MODE__|$6|" \
      -e "s|__BUNDLE_WAIT_MIN__|60|" -e "s|__COLLECT_GRACE_MIN__|120|" \
      "$REPO/aws/user_data.sh.tmpl" | tr -d '\r' > "$7"
  grep -q '__[A-Z_]*__' "$7" && die "unrendered placeholder in $7"
  return 0
}

# ---------------------------------------------------------------- launch
cmd_launch() {
  local go=0 commit="" max_hours=14 epochs=30 parallel=threads
  while [ $# -gt 0 ]; do
    case "$1" in
      --go) go=1 ;;
      --commit) commit="$2"; shift ;;
      --max-hours) max_hours="$2"; shift ;;
      --epochs) epochs="$2"; shift ;;
      --parallel) parallel="$2"; shift ;;
      *) die "unknown option $1" ;;
    esac
    shift
  done
  [ "$go" -eq 1 ] || die "refusing to launch: pass --go to start two c6a.4xlarge instances (billed by the hour; lifetime cap ${max_hours} h)"
  [[ "$max_hours" =~ ^[0-9]+$ ]] && [ "$max_hours" -ge 1 ] || die "--max-hours must be a positive integer"
  case "$parallel" in experiments|threads) ;; *) die "--parallel must be experiments or threads" ;; esac

  command -v aws >/dev/null && command -v ssh >/dev/null && command -v scp >/dev/null \
    && command -v git >/dev/null && command -v curl >/dev/null || die "need aws, ssh, scp, git, curl"
  [ -f "$KEY_FILE" ] || die "key file $KEY_FILE not found"
  awsr ec2 describe-key-pairs --key-names "$KEY_NAME" >/dev/null || die "key pair $KEY_NAME not found in $AWS_REGION"
  [ -z "$(live_instances)" ] || die "instances tagged $TAG_KEY=$TAG_VALUE already exist; run status or cleanup"

  commit=$(git -C "$REPO" rev-parse --verify "${commit:-HEAD}^{commit}") || die "unknown commit"
  for f in run_benchmark_snp.sh aws/verify_full_run.sh aws/expected_measurement.txt \
           schemes/plosha_rmfr/src/tests/test_tee_hardware_snp.sh; do
    git -C "$REPO" cat-file -e "$commit:$f" 2>/dev/null || die "commit $commit has no $f"
  done

  rm -rf "$STATE_DIR"; mkdir -p "$STATE_DIR"
  state_set commit "$commit"
  log "commit $commit; bundling"
  git -C "$REPO" branch -f plosha-full-run "$commit" >/dev/null
  git -C "$REPO" bundle create "$STATE_DIR/plosha.bundle" plosha-full-run >/dev/null 2>&1 \
    || die "git bundle failed"

  local myip vpc sg
  myip=$(curl -fsS https://checkip.amazonaws.com | tr -d '[:space:]')
  [[ "$myip" =~ ^[0-9.]+$ ]] || die "could not determine this machine's public IP"
  vpc=$(awsr ec2 describe-vpcs --filters Name=is-default,Values=true --query 'Vpcs[0].VpcId' --output text)
  sg=$(awsr ec2 create-security-group --group-name "$SG_NAME" \
         --description "PLOSHA full run SSH" --vpc-id "$vpc" \
         --tag-specifications "ResourceType=security-group,Tags=[{Key=$TAG_KEY,Value=$TAG_VALUE}]" \
         --query GroupId --output text)
  state_set sg "$sg"
  awsr ec2 authorize-security-group-ingress --group-id "$sg" --protocol tcp --port 22 \
    --cidr "$myip/32" >/dev/null
  log "security group $sg: SSH from $myip/32 only"

  local role mode id cpu
  for role in A B; do
    if [ "$role" = A ]; then mode=snp; cpu=(--cpu-options AmdSevSnp=enabled)
    else mode=native; cpu=(); fi
    render_user_data "$role" "$mode" "$commit" $(( max_hours * 60 )) "$epochs" "$parallel" \
      "$STATE_DIR/user_data_$role.sh"
    id=$(awsr ec2 run-instances --image-id "$AMI" --instance-type "$INSTANCE_TYPE" \
           "${cpu[@]}" --key-name "$KEY_NAME" --security-group-ids "$sg" \
           --instance-initiated-shutdown-behavior terminate \
           --block-device-mappings 'DeviceName=/dev/sda1,Ebs={VolumeSize=30,VolumeType=gp3,DeleteOnTermination=true}' \
           --user-data "$(fileurl "$STATE_DIR/user_data_$role.sh")" \
           --tag-specifications "ResourceType=instance,Tags=[{Key=$TAG_KEY,Value=$TAG_VALUE},{Key=Name,Value=plosha-full-$role-$mode}]" \
                                "ResourceType=volume,Tags=[{Key=$TAG_KEY,Value=$TAG_VALUE}]" \
           --query 'Instances[0].InstanceId' --output text) \
      || die "run-instances failed for $role; run: $0 cleanup"
    state_set "id_$role" "$id"
    log "launched $role ($mode): $id"
  done

  awsr ec2 wait instance-running --instance-ids "$(state_get id_A)" "$(state_get id_B)"
  for role in A B; do
    state_set "ip_$role" "$(ip_of "$(state_get id_$role)")"
    state_set "launch_$role" "$(awsr ec2 describe-instances --instance-ids "$(state_get id_$role)" \
      --query 'Reservations[0].Instances[0].LaunchTime' --output text)"
  done

  for role in A B; do
    local ip; ip=$(state_get "ip_$role")
    log "waiting for SSH on $role ($ip)"
    local ok=0
    for _ in $(seq 1 60); do rssh "$ip" true 2>/dev/null && { ok=1; break; }; sleep 10; done
    [ "$ok" -eq 1 ] || die "no SSH to $role ($ip); run: $0 cleanup"
    rscp "$STATE_DIR/plosha.bundle" "ubuntu@$ip:plosha.bundle"
    rssh "$ip" 'touch ~/plosha.bundle.ready'
    log "code bundle delivered to $role"
  done

  cat <<EOF

Launched. Instance A $(state_get id_A) ($(state_get ip_A)), B $(state_get id_B) ($(state_get ip_B)).
Both terminate themselves after ${max_hours} h at the latest.
Next:  $0 collect     (polls, pulls results, verifies, releases, deletes the SG)
       $0 status      (progress)
       $0 cleanup     (terminate everything now)
EOF
}

# ---------------------------------------------------------------- status
cmd_status() {
  awsr ec2 describe-instances --filters "Name=tag:$TAG_KEY,Values=$TAG_VALUE" \
    --query "Reservations[].Instances[].[InstanceId,State.Name,LaunchTime,PublicIpAddress,Tags[?Key=='Name']|[0].Value]" \
    --output table
  local role ip
  for role in A B; do
    ip=$(state_get "ip_$role"); [ -n "$ip" ] || continue
    echo "--- $role ($ip)"
    rssh "$ip" 'tail -3 ~/STATUS 2>/dev/null; [ -f ~/DONE ] && echo "DONE (exit $(cat ~/EXIT_CODE))"; tail -2 ~/run.log 2>/dev/null' \
      2>/dev/null || echo "  (no SSH)"
  done
}

# ---------------------------------------------------------------- collect
pull_results() {  # role -> 0 when results.tgz is local and intact
  local role=$1 ip; ip=$(state_get "ip_$role")
  rssh "$ip" 'test -f ~/DONE' 2>/dev/null || return 1
  mkdir -p "$STATE_DIR/results"
  local dst="$STATE_DIR/results/$role.tgz"
  for _ in 1 2 3 4 5; do
    rscp "ubuntu@$ip:results.tgz" "$dst.tmp" && tar tzf "$dst.tmp" >/dev/null \
      && mv "$dst.tmp" "$dst" && break
    sleep 10
  done
  [ -f "$dst" ] || return 1
  rm -rf "$STATE_DIR/results/$role"; mkdir -p "$STATE_DIR/results/$role"
  tar xzf "$dst" -C "$STATE_DIR/results/$role"
  log "$role results pulled (exit code $(cat "$STATE_DIR/results/$role/EXIT_CODE"))"
}

cmd_collect() {
  [ -n "$(state_get id_A)" ] || die "no launch state in $STATE_DIR"
  local got_A=0 got_B=0 role st
  while [ $got_A -eq 0 ] || [ $got_B -eq 0 ]; do
    for role in A B; do
      [ "$(eval echo \$got_$role)" -eq 1 ] && continue
      st=$(state_of "$(state_get id_$role)")
      case "$st" in
        terminated|shutting-down) die "$role is $st before its results were pulled (lifetime cap or failure); see $0 status" ;;
      esac
      if pull_results "$role"; then
        eval "got_$role=1"
        # B is released right away; A stays up to verify both trees.
        [ "$role" = B ] && rssh "$(state_get ip_B)" 'touch ~/COLLECTED' || true
      fi
    done
    [ $got_A -eq 1 ] && [ $got_B -eq 1 ] && break
    log "waiting (A pulled=$got_A, B pulled=$got_B); next poll in ${POLL_SEC}s"
    sleep "$POLL_SEC"
  done

  local ipA; ipA=$(state_get ip_A)
  log "verifying on A (snpguest available there)"
  rscp "$STATE_DIR/results/A.tgz" "ubuntu@$ipA:verify_A.tgz"
  rscp "$STATE_DIR/results/B.tgz" "ubuntu@$ipA:verify_B.tgz"
  set +e
  rssh "$ipA" 'rm -rf ~/verify && mkdir -p ~/verify/A ~/verify/B &&
               tar xzf ~/verify_A.tgz -C ~/verify/A && tar xzf ~/verify_B.tgz -C ~/verify/B &&
               SNPGUEST=/opt/snpguest/target/release/snpguest bash ~/plosha/aws/verify_full_run.sh ~/verify' \
    > "$STATE_DIR/results/verify_full_run.log" 2>&1
  local vcode=$?
  set -e
  cat "$STATE_DIR/results/verify_full_run.log"
  rssh "$ipA" 'touch ~/COLLECTED' || true
  log "verification exit code $vcode; instances released"

  log "waiting for both instances to terminate"
  awsr ec2 wait instance-terminated --instance-ids "$(state_get id_A)" "$(state_get id_B)" \
    || log "instances not terminated yet; run $0 cleanup"
  delete_sg
  log "results in $STATE_DIR/results (A/, B/, verify_full_run.log)"
  return $vcode
}

# ---------------------------------------------------------------- cleanup
delete_sg() {
  local sg
  for sg in $(awsr ec2 describe-security-groups \
                --filters "Name=group-name,Values=$SG_NAME" --query "SecurityGroups[].GroupId" --output text); do
    for _ in 1 2 3 4 5 6; do
      awsr ec2 delete-security-group --group-id "$sg" >/dev/null 2>&1 && { log "deleted $sg"; break; }
      sleep 10
    done
  done
}

cmd_cleanup() {
  local ids; ids=$(live_instances)
  if [ -n "$ids" ]; then
    log "terminating $ids"
    awsr ec2 terminate-instances --instance-ids $ids >/dev/null
    awsr ec2 wait instance-terminated --instance-ids $ids
  else
    log "no live instances tagged $TAG_KEY=$TAG_VALUE"
  fi
  delete_sg
  log "remaining: '$(live_instances)'"
}

case "${1:-}" in
  launch) shift; cmd_launch "$@" ;;
  collect) cmd_collect ;;
  status) cmd_status ;;
  cleanup) cmd_cleanup ;;
  *) sed -n '2,36p' "$0"; exit 1 ;;
esac
