#!/usr/bin/env bash
# Follows a SignPath signing request that was submitted earlier, for the release workflow.
#
# Usage: scripts/signing-request.sh retrieved <request id> <seconds>
#        scripts/signing-request.sh signed <request id> <seconds> <out.zip>
#   retrieved  waits until SignPath has downloaded the unsigned files. It does so with the submitting job's GitHub
#              token, which ends with that job.
#   signed     waits until the request is approved and signed, then saves the signed files to <out.zip>.
#   <seconds>  how long to wait. It only reads the request, so it can be run again for the same one.
#
# Needs SIGNPATH_ORGANIZATION_ID and SIGNPATH_API_TOKEN in the environment.
set -euo pipefail

# ready, failed or wait, from SignPath's status and workflowStatus (docs.signpath.io/build-system-integration).
verdict() { # verdict <retrieved|signed> <status> <workflowStatus>
    case "$1:$2:$3" in
    *:Completed:*) echo ready ;;
    *:Failed:* | *:Denied:* | *:Canceled:*) echo failed ;;
    retrieved:*:WaitingForApproval | retrieved:*:*Malware* | retrieved:*:QueuedForProcessing | retrieved:*:Processing) echo ready ;;
    *) echo wait ;;
    esac
}

# Its own test, on every run.
expect() {
    local got
    got=$(verdict "$1" "$2" "$3")
    [[ $got == "$4" ]] || { echo "signing-request.sh is wrong about '$1 $2 $3': $got, not $4" >&2; exit 1; }
}
expect retrieved InProgress Submitted wait
expect retrieved InProgress RetrievingArtifact wait
expect retrieved '' '' wait
expect retrieved Failed ArtifactRetrievalFailed failed
expect retrieved WaitingForApproval WaitingForApproval ready
expect retrieved InProgress QueuedForMalwareScanning ready
expect retrieved InProgress ScanningForMalware ready
expect retrieved InProgress Processing ready
expect retrieved InProgress SomethingNew wait
expect signed WaitingForApproval WaitingForApproval wait
expect signed InProgress Processing wait
expect signed '' '' wait
expect signed Completed Completed ready
expect signed Denied Denied failed
expect signed Canceled Canceled failed
expect signed Failed ProcessingFailed failed

mode=${1:-} id=${2:-} seconds=${3:-} out=${4:-}
if [[ ! $mode =~ ^(retrieved|signed)$ || ! $id =~ ^[0-9A-Fa-f-]{36}$ || ! $seconds =~ ^[0-9]+$ ]] || [[ $mode == signed && -z $out ]]; then
    sed -n '4,5s/^# //p' "$0" >&2
    exit 2
fi
url="https://app.signpath.io/Api/v1/${SIGNPATH_ORGANIZATION_ID:?}/SigningRequests/$id"
: "${SIGNPATH_API_TOKEN:?}"

# The token goes in on stdin: a process's arguments are visible to others. A call can take 15 minutes with its retries
# (a status call 11), which the workflow's time limits allow for.
get() {
    curl -fsSL --proto '=https' --retry 8 --retry-all-errors --retry-max-time 600 --max-time 300 -H @- "$@" <<<"Authorization: Bearer $SIGNPATH_API_TOKEN"
}

last=''
reply=$(mktemp) # a file, not stdout: curl's retry would add to the part of a reply it already wrote there
trap 'rm -f "$reply"' EXIT
while :; do
    get --max-time 60 -o "$reply" "$url/Status"
    status=$(jq -r '.status // ""' "$reply")
    workflow=$(jq -r '.workflowStatus // ""' "$reply")
    [[ "$status $workflow" == "$last" ]] || echo "$(date -u +%H:%M:%S) $status ($workflow)"
    last="$status $workflow"
    case $(verdict "$mode" "$status" "$workflow") in
    ready) break ;;
    failed)
        echo "::error::SignPath's request $id is $status ($workflow). For a new one with the same files, run the job \"Submit the files to SignPath\" again, not all jobs."
        exit 1
        ;;
    esac
    if ((SECONDS >= seconds)); then
        if [[ $(verdict retrieved "$status" "$workflow") == wait ]]; then
            echo "::error::SignPath has not downloaded the files of request $id: $status ($workflow). If \"Collect the signed files\" says so too, it no longer can: cancel the request on signpath.io, then run the job \"Submit the files to SignPath\" again, not all jobs."
        else
            echo "::error::SignPath's request $id is still $status ($workflow). Approve it on signpath.io, then use \"Re-run failed jobs\": this same request is read again, with no new build or approval."
        fi
        exit 1
    fi
    sleep 30
done
if [[ $mode == signed ]]; then get -o "$out" "$url/SignedArtifact"; fi
