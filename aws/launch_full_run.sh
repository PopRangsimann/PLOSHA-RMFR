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
#           [--split-a 1|3] [--split-b 1|3]
#        Create the SG (SSH from this machine's IP only), launch A and B with
#        aws/user_data.sh.tmpl, copy the code as a git bundle at SHA (default
#        HEAD). Refuses without --go. --split-a 3 replaces A by A1 (Exp3),
#        A2 (Exp2, Exp5) and A3 (Exp1, Exp4, Exp6); --split-b likewise. The
#        first instance of a platform measures the calibration and the others
#        receive that same file: the modelled clock then has the same costs on
#        all of them, as on one machine.
#    collect
#        Poll every instance over SSH every POLL_SEC seconds. When an instance
#        raises its DONE marker, pull results.tgz. When all are in, merge the
#        parts into results/A and results/B, run aws/verify_full_run.sh on an
#        SEV-SNP instance (it has snpguest), pull the verification log, release
#        the instances (they power off = terminate) and delete the SG. Exit
#        status = verification result. Restarting it resumes from the results
#        already pulled.
#    merge
#        Only the merge step of collect (no AWS access).
#    status
#        Show the tagged instances and, over SSH, each one's progress.
#    cleanup
#        Terminate every instance tagged Project=plosha-snp-full and delete
#        the SG. Does not ask; safe to run at any time.
#
#  Env (defaults): AWS_REGION=us-east-2 KEY_NAME=plosha-snp
#    KEY_FILE=~/.ssh/plosha-snp.pem AMI=ami-05ae021d2a6f8d5a2
#    INSTANCE_TYPE=c6a.4xlarge POLL_SEC=300
#    TAG_VALUE=plosha-snp-full SG_NAME=plosha-snp-full-sg (change both to
#    keep two runs apart; every subcommand then needs the same values)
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
TAG_VALUE="${TAG_VALUE:-plosha-snp-full}"
SG_NAME="${SG_NAME:-plosha-snp-full-sg}"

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

# Roles of this run (state file "roles"; runs before the split have none).
roles() { local r; r=$(state_get roles); echo "${r:-A B}"; }
role_mode() { case "$1" in A*) echo snp ;; B*) echo native ;; *) die "unknown role $1" ;; esac; }
role_experiments() {
  case "$1" in A|B) echo all ;; ?1) echo 3 ;; ?2) echo 2,5 ;; ?3) echo 1,4,6 ;; *) die "unknown role $1" ;; esac
}
split_roles() {  # letter count
  case "$2" in 1) echo "$1" ;; 3) echo "${1}1 ${1}2 ${1}3" ;; *) die "a platform can be split into 1 or 3 instances" ;; esac
}

render_user_data() {  # role mode commit max_min epochs parallel out experiments wait_cal
  sed -e "s|__ROLE__|$1|" -e "s|__MODE__|$2|" -e "s|__COMMIT__|$3|" \
      -e "s|__MAX_MIN__|$4|" -e "s|__EPOCHS__|$5|" -e "s|__PARALLEL_MODE__|$6|" \
      -e "s|__BUNDLE_WAIT_MIN__|60|" -e "s|__COLLECT_GRACE_MIN__|240|" \
      -e "s|__EXPERIMENTS__|$8|" -e "s|__WAIT_CAL__|$9|" \
      "$REPO/aws/user_data.sh.tmpl" | tr -d '\r' > "$7"
  grep -q '__[A-Z_]*__' "$7" && die "unrendered placeholder in $7"
  return 0
}

# ---------------------------------------------------------------- launch
cmd_launch() {
  local go=0 commit="" max_hours=14 epochs=30 parallel=threads split_a=1 split_b=1
  while [ $# -gt 0 ]; do
    case "$1" in
      --go) go=1 ;;
      --commit) commit="$2"; shift ;;
      --max-hours) max_hours="$2"; shift ;;
      --epochs) epochs="$2"; shift ;;
      --parallel) parallel="$2"; shift ;;
      --split-a) split_a="$2"; shift ;;
      --split-b) split_b="$2"; shift ;;
      *) die "unknown option $1" ;;
    esac
    shift
  done
  local roles_a roles_b all n_inst
  roles_a=$(split_roles A "$split_a") || exit 1
  roles_b=$(split_roles B "$split_b") || exit 1
  all="$roles_a $roles_b"; n_inst=$(echo $all | wc -w)
  [ "$go" -eq 1 ] || die "refusing to launch: pass --go to start $n_inst c6a.4xlarge instances (billed by the hour; lifetime cap ${max_hours} h)"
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

  # All instances must fit into the On-Demand Standard vCPU quota together
  # with what is already running.
  local quota used vcpus
  vcpus=$(awsr ec2 describe-instance-types --instance-types "$INSTANCE_TYPE" \
            --query 'InstanceTypes[0].VCpuInfo.DefaultVCpus' --output text)
  quota=$(awsr service-quotas get-service-quota --service-code ec2 --quota-code L-1216C47A \
            --query 'Quota.Value' --output text) || die "could not read the vCPU quota"
  used=$(awsr ec2 describe-instances --filters "Name=instance-state-name,Values=pending,running" \
           --query 'Reservations[].Instances[].[CpuOptions.CoreCount,CpuOptions.ThreadsPerCore]' --output text \
         | awk '{n += $1 * $2} END {print n + 0}')
  log "vCPU quota ${quota%.*}, in use $used, needed $(( n_inst * vcpus ))"
  [ $(( used + n_inst * vcpus )) -le "${quota%.*}" ] || die "not enough vCPU quota for $n_inst instances"

  rm -rf "$STATE_DIR"; mkdir -p "$STATE_DIR"
  state_set roles "$all"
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

  local role mode id cpu wait_cal ids=()
  for role in $all; do
    mode=$(role_mode "$role")
    if [ "$mode" = snp ]; then cpu=(--cpu-options AmdSevSnp=enabled); else cpu=(); fi
    case "$role" in ?2|?3) wait_cal=1 ;; *) wait_cal=0 ;; esac
    render_user_data "$role" "$mode" "$commit" $(( max_hours * 60 )) "$epochs" "$parallel" \
      "$STATE_DIR/user_data_$role.sh" "$(role_experiments "$role")" "$wait_cal"
    id=$(awsr ec2 run-instances --image-id "$AMI" --instance-type "$INSTANCE_TYPE" \
           ${cpu[@]+"${cpu[@]}"} --key-name "$KEY_NAME" --security-group-ids "$sg" \
           --instance-initiated-shutdown-behavior terminate \
           --block-device-mappings 'DeviceName=/dev/sda1,Ebs={VolumeSize=30,VolumeType=gp3,DeleteOnTermination=true}' \
           --user-data "$(fileurl "$STATE_DIR/user_data_$role.sh")" \
           --tag-specifications "ResourceType=instance,Tags=[{Key=$TAG_KEY,Value=$TAG_VALUE},{Key=Name,Value=plosha-full-$role-$mode}]" \
                                "ResourceType=volume,Tags=[{Key=$TAG_KEY,Value=$TAG_VALUE}]" \
           --query 'Instances[0].InstanceId' --output text) \
      || die "run-instances failed for $role; run: $0 cleanup"
    state_set "id_$role" "$id"
    ids+=("$id")
    log "launched $role ($mode, experiments $(role_experiments "$role")): $id"
  done

  awsr ec2 wait instance-running --instance-ids "${ids[@]}"
  for role in $all; do
    state_set "ip_$role" "$(ip_of "$(state_get id_$role)")"
    state_set "launch_$role" "$(awsr ec2 describe-instances --instance-ids "$(state_get id_$role)" \
      --query 'Reservations[0].Instances[0].LaunchTime' --output text)"
  done

  for role in $all; do
    local ip; ip=$(state_get "ip_$role")
    log "waiting for SSH on $role ($ip)"
    local ok=0
    for _ in $(seq 1 60); do rssh "$ip" true 2>/dev/null && { ok=1; break; }; sleep 10; done
    [ "$ok" -eq 1 ] || die "no SSH to $role ($ip); run: $0 cleanup"
    rscp "$STATE_DIR/plosha.bundle" "ubuntu@$ip:plosha.bundle"
    rssh "$ip" 'touch ~/plosha.bundle.ready'
    log "code bundle delivered to $role"
  done

  [ "$split_a" -eq 1 ] || share_calibration A
  [ "$split_b" -eq 1 ] || share_calibration B

  echo
  for role in $all; do echo "Launched $role: $(state_get "id_$role") ($(state_get "ip_$role"))"; done
  cat <<EOF
They terminate themselves after ${max_hours} h at the latest.
Next:  $0 collect     (polls, pulls results, verifies, releases, deletes the SG)
       $0 status      (progress)
       $0 cleanup     (terminate everything now)
EOF
}

# The first instance of a split platform measures the calibration; hand the
# finished file (the benchmark log has moved on to stage 2) to the others.
share_calibration() {  # letter
  local p=$1 mode role ip src="$STATE_DIR/calibration_$1.txt" ok=0
  mode=$(role_mode "$p"); ip=$(state_get "ip_${p}1")
  log "waiting for the calibration measured on ${p}1"
  for _ in $(seq 1 180); do
    if rssh "$ip" 'grep -q "^\[2/4\]" ~/run.log' 2>/dev/null \
       && rscp "ubuntu@$ip:plosha/schemes/plosha_rmfr/calibration_$mode.txt" "$src" && [ -s "$src" ]; then
      ok=1; break
    fi
    sleep 15
  done
  [ "$ok" -eq 1 ] || die "no calibration from ${p}1; run: $0 cleanup"
  for role in ${p}2 ${p}3; do
    ip=$(state_get "ip_$role")
    rscp "$src" "ubuntu@$ip:calibration.in"
    rssh "$ip" 'touch ~/calibration.ready'
    log "calibration of ${p}1 delivered to $role"
  done
}

# ---------------------------------------------------------------- status
cmd_status() {
  awsr ec2 describe-instances --filters "Name=tag:$TAG_KEY,Values=$TAG_VALUE" \
    --query "Reservations[].Instances[].[InstanceId,State.Name,LaunchTime,PublicIpAddress,Tags[?Key=='Name']|[0].Value]" \
    --output table
  local role ip
  for role in $(roles); do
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

# Joins the parts of a split platform into one tree, results/A or results/B, as
# one instance running every experiment would have produced it. Each experiment
# must come from exactly one part, and all parts must hold the same calibration.
merge_parts() {  # letter
  local p=$1 mode part dst src d f code=0 c n=0
  mode=$(role_mode "$p"); dst="$STATE_DIR/results/$p"
  rm -rf "$dst" "$dst.tgz"; mkdir -p "$dst/plosha/schemes/plosha_rmfr"
  for part in ${p}1 ${p}2 ${p}3; do
    src="$STATE_DIR/results/$part/plosha/schemes/plosha_rmfr"
    [ -d "$src" ] || { echo "ERROR: no results of $part" >&2; return 1; }
    c=$(cat "$STATE_DIR/results/$part/EXIT_CODE" 2>/dev/null || echo 99)
    [ "$c" = 0 ] || code=$c
    f="calibration_$mode.txt"
    if [ -f "$dst/plosha/schemes/plosha_rmfr/$f" ]; then
      cmp -s "$src/$f" "$dst/plosha/schemes/plosha_rmfr/$f" \
        || { echo "ERROR: $part has another calibration than ${p}1" >&2; return 1; }
    else
      cp "$src/$f" "$dst/plosha/schemes/plosha_rmfr/$f" || return 1
    fi
    for d in "$src"/exp[1-6]_*; do
      [ -d "$d" ] || continue
      [ ! -e "$dst/plosha/schemes/plosha_rmfr/$(basename "$d")" ] \
        || { echo "ERROR: $(basename "$d") is in more than one part of $p" >&2; return 1; }
      cp -r "$d" "$dst/plosha/schemes/plosha_rmfr/" || return 1
    done
    # The VLEK belongs to the host of the part, so each part keeps its own.
    if [ "$mode" = snp ]; then
      mkdir -p "$dst/parts/$part"
      cp -r "$src/snp_certs" "$dst/parts/$part/" || return 1
      ls "$src" | grep -E '^exp[1-6]_' | tr '\n' ' ' > "$dst/parts/$part/exp_dirs"
    fi
    n=$((n + 1))
  done
  echo "$code" > "$dst/EXIT_CODE"
  tar czf "$dst.tgz" -C "$dst" . || return 1
  log "merged $n parts into results/$p (exit code $code)"
}

cmd_merge() {
  local p
  for p in A B; do
    case " $(roles) " in *" ${p}1 "*) merge_parts "$p" || die "merging $p failed" ;; esac
  done
}

cmd_collect() {
  local all role st left ids=()
  all=$(roles)
  for role in $all; do
    [ -n "$(state_get "id_$role")" ] || die "no launch state for $role in $STATE_DIR"
    ids+=("$(state_get "id_$role")")
  done
  # The SEV-SNP instance that verifies stays up until the end; the others are
  # released as soon as their results are here.
  local verifier; verifier=$(echo $all | cut -d' ' -f1)
  while :; do
    left=""
    for role in $all; do
      [ -f "$STATE_DIR/results/$role/EXIT_CODE" ] && continue
      st=$(state_of "$(state_get "id_$role")")
      case "$st" in
        terminated|shutting-down) die "$role is $st before its results were pulled (lifetime cap or failure); see $0 status" ;;
      esac
      if pull_results "$role"; then
        [ "$role" = "$verifier" ] || rssh "$(state_get "ip_$role")" 'touch ~/COLLECTED' || true
      else
        left="$left $role"
      fi
    done
    [ -n "$left" ] || break
    log "waiting for$left; next poll in ${POLL_SEC}s"
    sleep "$POLL_SEC"
  done
  cmd_merge

  local ipA; ipA=$(state_get "ip_$verifier")
  log "verifying on $verifier (snpguest available there)"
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

  log "waiting for all instances to terminate"
  awsr ec2 wait instance-terminated --instance-ids "${ids[@]}" \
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
  merge) cmd_merge ;;
  status) cmd_status ;;
  cleanup) cmd_cleanup ;;
  *) sed -n '2,52p' "$0"; exit 1 ;;
esac
