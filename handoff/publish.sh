#!/bin/bash
# One-off: create the six hand-off issues, fill their numbers into HANDOFF.md,
# commit, push this branch and open the HANDOFF PR. Needs gh (logged in).
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
REPO=PopRangsimann/PLOSHA-RMFR
BR=$(git rev-parse --abbrev-ref HEAD)
titles=(
 "Hand-off 1: push evidence fixes (25912f4) and open PR on top of #13"
 "Hand-off 2: review and merge the PR stack (7, 10, 11, 13, fix PR, 9)"
 "Hand-off 3: define \\sample in the tex (line 2371) and fix overfull boxes"
 "Hand-off 4: full Exp1-6 run on AWS SEV-SNP + native twin"
 "Hand-off 5: figures and statistics from the AWS SEV-SNP results"
 "Hand-off 6: close PENDING-AWS traceability rows and put AWS numbers in the paper")
for i in 1 2 3 4 5 6; do
  url=$(gh issue create -R "$REPO" -t "${titles[$((i-1))]}" -F "handoff/issues/i$i.md" -a Ppdfd)
  n=${url##*/}; [[ "$n" =~ ^[0-9]+$ ]] || { echo "bad issue url $url"; exit 1; }
  sed -i "s/{{I$i}}/#$n/" HANDOFF.md
  echo "issue $i -> $url"
done
! grep -n '{{I[0-9]}}' HANDOFF.md
git add HANDOFF.md && git commit -m "HANDOFF.md: link the hand-off issues"
git push -u origin "$BR"
gh pr create -R "$REPO" -B main -H "$BR" -t "Hand-off: HANDOFF.md and step issues" -F handoff/pr_body.md
