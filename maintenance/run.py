#!/usr/bin/env python3
"""Scheduled fork maintenance. Agents never touch the user's worktree; after an upstream sync this script only
fast-forwards the local main branch when that is safe."""
import argparse
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

ROOT = Path('/home/wilf/.local/share/hyprland-maintenance')
STATE = Path('/home/wilf/.local/state/hyprland-maintenance')
REPO = 'gfhdhytghd/Hyprland'
UPSTREAM = 'https://github.com/hyprwm/Hyprland.git'
LOCAL = Path('/home/wilf/data/Hyprland')
# Fork main needs the DRM color pipeline API from the aquamarine fork; flake.nix pins its master branch.
AQ_REPO = 'gfhdhytghd/aquamarine'
AQ_UPSTREAM = 'https://github.com/hyprwm/aquamarine.git'
AQ_LOCAL = Path('/home/wilf/data/aquamarine')
LOGFILE = STATE / 'maintenance.log'
MODE = '-'
FEISHU_USER = 'ou_3db23cf05c03b4942c355797cc88e8f9'
REPORT = {'done': [], 'attention': []}
REPORT_NAME = 'Hyprland fork 运维'
NETWORK_RETRY_DELAYS = (60, 60, 60, 600)
TRANSIENT_NETWORK_ERROR = re.compile(
    r'Could not resolve host|Temporary failure in name resolution|Failed to connect|'
    r'Connection timed out|Connection refused|Connection reset|Operation timed out|timed out|'
    r'\b(?:SSL|TLS|gnutls)(?:\b|_)|RPC failed|early EOF|unexpected disconnect|'
    r'The remote end hung up unexpectedly|'
    r'\b(?:HTTP(?:/[\d.]+)?[ :]+|returned error:\s*)(?:500|502|503|504)\b|'
    r'error connecting to api\.github\.com|dial tcp|i/o timeout|no such host|\bEOF\b',
    re.IGNORECASE,
)
NON_RETRYABLE_ERROR = re.compile(
    r'^usage:|\b(?:HTTP(?:/[\d.]+)?[ :]+|returned error:\s*)4\d\d\b|'
    r'Authentication failed|Bad credentials|authentication required|gh auth login|'
    r'repository not found|non-fast-forward|\[rejected\]|'
    r'SSL certificate problem|certificate verif(?:y|ication) failed',
    re.IGNORECASE | re.MULTILINE,
)
RUN_STAMP = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
# Appended to every agent task: the receipt feeds the Feishu report, so it must be written for the user.
RECEIPT_RULES = '''The receipt summary must be Chinese, user-facing, at most 300 characters, and describe actions and evidence.
It is sent verbatim to the user's Feishu DM. Reasons must also be Chinese.
Add optional "attention":"..." in Chinese only when the user personally must act: a tier-3 PR awaits their
decision, an auto/* PR was opened, a contributor asks for the maintainer personally, or a manual step the
script is not allowed to perform (release, tag, marketplace submission, merging its own tier-3 PR).
Otherwise omit attention.
Set "idle": true when you posted, pushed, merged and closed nothing (for example no new activity since your last reply); such runs are not reported to the user.'''


class Transient(Exception):
    """Temporary service failure; leave work unhandled for the next timer."""


def log(message):
    """Print for the journal and append to a persistent log; the user journal doesn't keep these runs."""
    print(message, flush=True)
    try:
        STATE.mkdir(parents=True, exist_ok=True)
        if LOGFILE.exists() and LOGFILE.stat().st_size > 5 * 1024 * 1024:
            LOGFILE.replace(LOGFILE.with_suffix('.log.1'))
        stamp = datetime.datetime.now().astimezone().isoformat(timespec='seconds')
        with LOGFILE.open('a') as output:
            for line in str(message).splitlines() or ['']:
                output.write(f'{stamp} [{MODE}] {line}\n')
    except OSError:
        pass


def feishu(text, urgent=False):
    """Direct message to the user through lark-cli's bot identity. Best effort: never raises."""
    try:
        text = text[:2999] + '…' if len(text) > 3000 else text
        if os.environ.get('HYPR_MAINT_FEISHU') == '0':
            log(f'feishu: 仅记录（加急={urgent}）\n{text}')
            return
        key = f'{RUN_STAMP}-{MODE[:16]}-{"urgent" if urgent else "done"}'
        result = subprocess.run(['lark-cli', 'im', '+messages-send', '--as', 'bot', '--user-id', FEISHU_USER,
                                 '--text', text, '--idempotency-key', key],
                                capture_output=True, text=True, timeout=60, cwd=STATE)
        if result.returncode != 0:
            raise RuntimeError(f'发送失败：{result.returncode} {result.stderr}')
        payload = json.loads(result.stdout)
        if payload.get('ok') is not True:
            raise RuntimeError(f'发送失败：{result.stdout}')
        message_id = payload['data']['message_id']
        if not message_id:
            raise RuntimeError('发送结果缺少 message_id')
        if urgent:
            result = subprocess.run(['lark-cli', 'im', 'messages', 'urgent_app', '--as', 'bot',
                                     '--message-id', message_id, '--user-id-type', 'open_id',
                                     '--data', json.dumps({'user_id_list': [FEISHU_USER]})],
                                    capture_output=True, text=True, timeout=60, cwd=STATE)
            if result.returncode != 0 or json.loads(result.stdout).get('ok') is not True:
                raise RuntimeError(f'加急失败：{result.returncode} {result.stderr} {result.stdout}')
    except Exception as error:
        log(f'feishu: {type(error).__name__}: {error}')


def report():
    heading = f'[{REPORT_NAME} {MODE}]'
    if REPORT['done']:
        stamp = datetime.datetime.now().astimezone().strftime('%m-%d %H:%M %Z')
        feishu(f'{heading} {stamp}\n已完成 {len(REPORT["done"])} 项：\n\n' + '\n\n'.join(REPORT['done']))
    if REPORT['attention']:
        feishu(f'{heading} 需要你处理 {len(REPORT["attention"])} 项：\n\n' + '\n\n'.join(REPORT['attention']), urgent=True)


def report_attention(key, error, target=None):
    text = f'{key}：{error}'
    REPORT['attention'].append(text + (f'\n记录：{target}' if target else ''))


def report_done(key, title, receipt, target):
    if receipt.get('idle'):
        log(f'idle: {key}')
        return
    text = f'{key} {title}\n{receipt.get("summary", "")}'
    for push in receipt.get('pushed', []):
        text += f'\n推送：{push["branch"]}@{push["sha"][:9]}'
    REPORT['done'].append(text + f'\n记录：{target}')


def agent(key, title, target, checkout, task):
    try:
        receipt = claude(target, checkout, task)
        if receipt.get('attention'):
            report_attention(f'{key} {title}', receipt['attention'], target)
        if receipt.get('status') != 'completed':
            raise RuntimeError(receipt.get('reason') or '任务未完成，保留记录以便重试')
        return receipt
    except Transient:
        raise
    except Exception as error:
        report_attention(key, f'代理运行失败（{type(error).__name__}）：{error}', target)
        raise


def run(*args, cwd=None):
    return subprocess.check_output(args, cwd=cwd, text=True, stderr=None).strip()


def run_net(*args, cwd=None, check=True, stdout=subprocess.PIPE, clone_target=None):
    """Run a network command, retrying transient failures in place."""
    clean_clone = clone_target is not None and not clone_target.exists()
    for attempt, delay in enumerate((*NETWORK_RETRY_DELAYS, None), 1):
        result = subprocess.run(args, cwd=cwd, stdout=stdout, stderr=subprocess.PIPE, text=True)
        if result.stderr:
            print(result.stderr.rstrip('\n'), file=sys.stderr, flush=True)
        if result.returncode == 0:
            return result

        transient = TRANSIENT_NETWORK_ERROR.search(result.stderr)
        if not transient and args[0] == 'gh' and result.stdout:
            transient = (TRANSIENT_NETWORK_ERROR.search(result.stdout)
                         and not NON_RETRYABLE_ERROR.search(result.stdout))
        if delay is None or not transient or NON_RETRYABLE_ERROR.search(result.stderr):
            if check:
                result.check_returncode()
            return result

        if clean_clone and clone_target.is_dir():
            shutil.rmtree(clone_target)
        first_line = (result.stderr.strip() or f'exit {result.returncode}').splitlines()[0]
        print(f'network retry {attempt}/{len(NETWORK_RETRY_DELAYS)} in {delay}s: {" ".join(args)}: {first_line}',
              file=sys.stderr, flush=True)
        time.sleep(delay)


def api(endpoint, *options):
    command = ('gh', 'api', *options, endpoint)
    try:
        output = run_net(*command).stdout.strip()
    except subprocess.CalledProcessError as error:
        raise Transient(f'{" ".join(command)}: {error}') from error
    return json.loads(output) if output else None


def paginate(endpoint):
    pages = api(endpoint, '--paginate', '--slurp')
    return [item for page in pages for item in page]


def pick(value, *fields):
    return {field: (value or {}).get(field) for field in fields}


def comment_snapshot(comment, *fields):
    return dict(pick(comment, 'id', 'body', *fields), user=pick(comment.get('user'), 'login'))


def snapshot(item):
    number = item['number']
    path = f'repos/{REPO}'
    issue = api(f'{path}/issues/{number}')
    result = {'issue': dict(pick(issue, 'number', 'title', 'body', 'state', 'state_reason', 'locked'),
                            labels=None if issue.get('labels') is None else [pick(label, 'name') for label in issue['labels']],
                            assignees=None if issue.get('assignees') is None else [pick(user, 'login') for user in issue['assignees']],
                            milestone=pick(issue.get('milestone'), 'title')),
              'comments': [comment_snapshot(comment) for comment in paginate(f'{path}/issues/{number}/comments?per_page=100')]}
    if 'pull_request' in item:
        pull = api(f'{path}/pulls/{number}')
        result['pull'] = dict(pick(pull, 'draft', 'state', 'merged', 'merge_commit_sha'),
                              head=pick(pull.get('head'), 'sha'), base=pick(pull.get('base'), 'ref'))
        result['reviews_pr'] = [comment_snapshot(review, 'state', 'commit_id')
                                for review in paginate(f'{path}/pulls/{number}/reviews?per_page=100')]
        result['comments_pr'] = [comment_snapshot(comment, 'path', 'line', 'commit_id')
                                 for comment in paginate(f'{path}/pulls/{number}/comments?per_page=100')]
    return result


def notify(summary, body='', urgency='normal'):
    # Best effort: the timer runs in the user session, but there may be no notification daemon.
    subprocess.run(['notify-send', '--app-name=Hyprland fork', f'--urgency={urgency}', summary, body[:500]],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True).encode()).hexdigest()


def workspace(label, slug=REPO, upstream=UPSTREAM, branch='main', reference=LOCAL):
    target = STATE / 'runs' / (datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S%fZ') + '-' + label)
    target.mkdir(parents=True)
    repo = target / 'repo'
    run_net('git', 'clone', '--reference-if-able', str(reference), '--dissociate', '--single-branch',
            '--branch', branch, f'https://github.com/{slug}.git', str(repo), clone_target=repo)
    run('git', 'remote', 'add', 'upstream', upstream, cwd=repo)
    run('git', 'config', 'user.name', 'gfhdhytghd', cwd=repo)
    run('git', 'config', 'user.email', '3391146750@qq.com', cwd=repo)
    return target, repo


def claude(target, repo, task):
    prompt = (ROOT / 'instructions.txt').read_text() + '\n\nTASK:\n' + task
    (target / 'prompt.txt').write_text(prompt)
    with (target / 'claude.json').open('w') as output:
        process = subprocess.run(['claude', '-p', '--model', 'opus', '--output-format', 'json',
                        '--permission-mode', 'acceptEdits', '--permission-prompts', 'none',
                        '--allowedTools', 'Bash,Read,Write,Edit,Glob,Grep,Agent', '--', prompt],
                       cwd=repo, stdout=output, stderr=subprocess.PIPE, text=True, check=False, timeout=18000)
    failure = f'Claude exit={process.returncode}; stderr tail: {(process.stderr or "")[-1000:]}; 记录：{target}'
    try:
        result = json.loads((target / 'claude.json').read_text())
        if not isinstance(result, dict):
            raise ValueError('Claude JSON is not an object')
    except (OSError, ValueError) as error:
        raise Transient(f'{failure}; invalid claude.json: {error}') from error
    status = result.get('api_error_status')
    message = str(result.get('result') or '')
    if (process.returncode != 0 or result.get('api_error') or status == 429
            or (isinstance(status, int) and status >= 500)
            or 'usage_limit' in message.lower() or 'weekly limit' in message.lower()):
        raise Transient(f'{failure}; api_error={result.get("api_error")} status={status}; {message}')
    log(f"agent run {target.name}: cost=${result.get('total_cost_usd') or 0:.2f} turns={result.get('num_turns')} error={result.get('is_error')}")
    if result.get('permission_denials'):
        # A denied call is a warning, not a failure: the receipt below is the authority on whether the item is handled.
        log('denied tool calls: ' + '; '.join(d.get('tool_input', {}).get('command', d.get('tool_name', '?'))
                                             for d in result['permission_denials']).replace('\n', ' ')[:120])
    if result.get('is_error'):
        log(result.get('result', ''))
        raise RuntimeError(f'Claude 运行失败；记录：{target}')
    log(result.get('result', ''))
    receipt = json.loads((target / 'receipt.json').read_text())
    log(f'receipt {target.name}: {receipt}')
    return receipt


def update_local(remote_main, local_repo=LOCAL, slug=REPO, branch='main'):
    """Fast-forward the user's local branch to the published fork branch, never discarding local work."""
    if not (local_repo / '.git').exists():
        return 'no local checkout'
    remote_name = next((name for name in run('git', 'remote', cwd=local_repo).split()
                        if run('git', 'remote', 'get-url', name, cwd=local_repo).rstrip('/').removesuffix('.git').endswith(slug)), None)
    if not remote_name:
        return f'no remote for {slug} in {local_repo}'
    run_net('git', 'fetch', '--quiet', remote_name, branch, cwd=local_repo)
    local = run('git', 'rev-parse', f'refs/heads/{branch}', cwd=local_repo)
    if local == remote_main:
        return f'local {branch} already up to date'
    if subprocess.run(['git', 'merge-base', '--is-ancestor', local, remote_main], cwd=local_repo).returncode != 0:
        return f'local {branch} {local[:9]} has commits not on {remote_name}/{branch}; left untouched'
    current = run('git', 'branch', '--show-current', cwd=local_repo)
    checkouts = [line for line in run('git', 'worktree', 'list', '--porcelain', cwd=local_repo).splitlines()
                 if line == f'branch refs/heads/{branch}']
    if checkouts and current != branch:
        return f'{branch} is checked out in another worktree; left untouched'
    if current == branch:
        if run('git', 'status', '--porcelain', '--untracked-files=no', cwd=local_repo):
            return f'{branch} is checked out with uncommitted changes; left untouched'
        run('git', 'merge', '--ff-only', '--quiet', remote_main, cwd=local_repo)
    else:
        run('git', 'update-ref', f'refs/heads/{branch}', remote_main, local, cwd=local_repo)
    return f'local {branch} fast-forwarded {local[:9]}..{remote_main[:9]}'


def head(url, ref):
    return run_net('git', 'ls-remote', url, ref).stdout.split()[0]


def mirror_tags(repo):
    """Push upstream tags the fork lacks (release version tags); never moves a tag the fork already has."""
    run_net('git', 'fetch', '--quiet', '--no-tags', 'upstream', '+refs/tags/*:refs/tags/*', cwd=repo)
    upstream = run_net('git', 'ls-remote', '--tags', 'upstream', cwd=repo).stdout.strip()
    theirs = {line.split()[1] for line in upstream.splitlines() if not line.endswith('^{}')}
    origin = run_net('git', 'ls-remote', '--tags', 'origin', cwd=repo).stdout.strip()
    ours = {line.split()[1] for line in origin.splitlines() if not line.endswith('^{}')}
    missing = sorted(theirs - ours)
    if not missing:
        return
    result = run_net('git', 'push', '--quiet', 'origin', *missing, cwd=repo, check=False, stdout=None)
    log(f"{repo}: mirrored tags {', '.join(tag.removeprefix('refs/tags/') for tag in missing)}"
        + ('' if result.returncode == 0 else ' (push failed)'))


def sync_aquamarine(check):
    """Merge upstream aquamarine main into the fork's master, which Hyprland fork main builds against."""
    upstream = head(AQ_UPSTREAM, 'refs/heads/main')
    fork = head(f'https://github.com/{AQ_REPO}.git', 'refs/heads/master')
    log(f'aquamarine upstream={upstream} fork={fork}')
    if check:
        return fork
    target, repo = workspace('aq-sync', AQ_REPO, AQ_UPSTREAM, 'master', AQ_LOCAL)
    run_net('git', 'fetch', 'upstream', 'main', cwd=repo)
    # Keep the fork's main branch a plain mirror of upstream; a non fast-forward push just fails and is logged.
    result = run_net('git', 'push', 'origin', f'{upstream}:refs/heads/main', cwd=repo, check=False, stdout=None)
    if result.returncode != 0:
        log('aquamarine: could not fast-forward fork main to upstream main')
    mirror_tags(repo)
    if subprocess.run(['git', 'merge-base', '--is-ancestor', upstream, 'HEAD'], cwd=repo).returncode == 0:
        log('aquamarine: all upstream main commits are already integrated.')
        return fork
    receipt = agent(AQ_REPO, '分支同步', target, repo, f'''Synchronize ALL commits from hyprwm/aquamarine upstream/main through {upstream} into
origin/master of the fork {AQ_REPO} (this checkout). The fork's master carries DRM color pipeline / HDR
metadata work that gfhdhytghd/Hyprland main depends on; its flake.nix pins {AQ_REPO}/master. Merge the
upstream main history; do not cherry-pick. Resolve conflicts preserving the fork's API and fixes
The fork follows upstream's version: VERSION and the library SOVERSION must end up exactly as upstream
main has them (the fork keeps no version of its own); fix anything that depends on the old number.
Build aquamarine and run its tests. Install it into a prefix inside {target} (never a system path, never
/home/wilf/data/aquamarine/.prefix), then clone https://github.com/{REPO}.git main into {target} and verify
it configures, builds and passes unit tests against that prefix (PKG_CONFIG_PATH). If Hyprland fork main
no longer builds because of upstream aquamarine API changes, do not publish; preserve the merge on a named
branch of {AQ_REPO} and report the blocker. Push master normally (no force). Do not push to {REPO};
the Hyprland sync step updates its flake.lock afterwards.
After successful push, write {target}/receipt.json with {{"status":"completed","summary":"..."}}.
Otherwise write {{"status":"blocked","reason":"...","summary":"..."}} for retry.
{RECEIPT_RULES}''')
    remote = run_net('git', 'ls-remote', 'origin', 'refs/heads/master', cwd=repo).stdout.split()[0]
    run_net('git', 'fetch', 'origin', 'master', cwd=repo)
    run('git', 'merge-base', '--is-ancestor', upstream, remote, cwd=repo)
    try:
        local = update_local(remote, AQ_LOCAL, AQ_REPO, 'master')
    except subprocess.CalledProcessError as error:
        local = f'local update failed: {error}'
    report_done(AQ_REPO, f'master {remote[:9]} 发布完成',
                dict(receipt, pushed=[{'branch': 'master', 'sha': remote}]), target)
    log(f'aquamarine fork master {remote[:9]} published; {local}.')
    notify('Upstream aquamarine synced into fork', f'master {remote[:9]}; {local}; reinstall .prefix if you build against it')
    return remote


def pinned_aquamarine(repo):
    lock = json.loads((repo / 'flake.lock').read_text())
    return lock['nodes']['aquamarine']['locked'].get('rev')


def sync(check):
    # aquamarine first: Hyprland fork main builds against the fork's aquamarine master.
    aq_error = None
    try:
        aq_master = sync_aquamarine(check)
    except Transient as error:
        log(f'{AQ_REPO}: transient: {error}')
        aq_master = head(f'https://github.com/{AQ_REPO}.git', 'refs/heads/master')
    except Exception as error:
        aq_error = f'aquamarine sync failed: {type(error).__name__}: {error}'
        log(aq_error)
        notify('aquamarine fork sync needs attention', aq_error, 'critical')
        aq_master = head(f'https://github.com/{AQ_REPO}.git', 'refs/heads/master')
    upstream = head(UPSTREAM, 'refs/heads/main')
    fork = head(f'https://github.com/{REPO}.git', 'refs/heads/main')
    log(f'upstream={upstream} fork={fork}')
    if check:
        return
    target, repo = workspace('sync')
    run_net('git', 'fetch', 'upstream', 'main', cwd=repo)
    mirror_tags(repo)
    pinned = pinned_aquamarine(repo)
    stale_pin = pinned != aq_master
    if subprocess.run(['git', 'merge-base', '--is-ancestor', upstream, 'HEAD'], cwd=repo).returncode == 0 and not stale_pin:
        log('All upstream main commits are already integrated.')
        if aq_error:
            raise RuntimeError(aq_error)
        return
    pin_task = (f'''
Also update the flake.lock `aquamarine` input from {pinned} to {AQ_REPO} master {aq_master}
(`nix flake update aquamarine` if nix is available, otherwise edit the locked rev/narHash/lastModified
consistently, getting narHash via `nix flake prefetch` or GitHub). Before publishing, build and unit-test
this main against aquamarine {aq_master} installed into a prefix inside {target} (never a system path).
If they are incompatible, keep the old pin, still publish the upstream merge if it is verified,
and report the blocker.''' if stale_pin else '')
    receipt = agent(REPO, '分支同步', target, repo, f'''Synchronize ALL commits from upstream/main through {upstream} into origin/main.{pin_task}
This includes every PR merged upstream, plus direct main commits. Version numbers follow upstream:
VERSION and dependency minimum versions (e.g. AQUAMARINE_MINIMUM_VERSION) take upstream's values, raised
only where fork main truly needs newer. Merge the upstream main history;
do not independently cherry-pick PRs, tags, or unmerged branches. Resolve conflicts preserving fork policy,
fork-specific features, and fixes. Build and run applicable tests before publishing. Push main normally
(no force). If remote main moves, fetch and incorporate its changes, then revalidate. If correctness
cannot be established, preserve work on a named branch and report the blocker; do not publish broken main.
After the push, the automation itself fast-forwards the user's local checkout; do not touch it yourself.
After successful push, write {target}/receipt.json with {{"status":"completed","summary":"..."}}.
Otherwise write {{"status":"blocked","reason":"...","summary":"..."}} for retry.
{RECEIPT_RULES}''')
    remote = run_net('git', 'ls-remote', 'origin', 'refs/heads/main', cwd=repo).stdout.split()[0]
    run_net('git', 'fetch', 'origin', 'main', cwd=repo)
    run('git', 'merge-base', '--is-ancestor', upstream, remote, cwd=repo)
    try:
        local = update_local(remote)
    except subprocess.CalledProcessError as error:
        local = f'local update failed: {error}'
    report_done(REPO, f'main {remote[:9]} 发布完成',
                dict(receipt, pushed=[{'branch': 'main', 'sha': remote}]), target)
    log(f'Fork main {remote[:9]} published; {local}.')
    notify('Upstream synced into fork', f'main {remote[:9]}; {local}')
    if aq_error:
        raise RuntimeError(aq_error)


def triage(check):
    items = paginate(f'repos/{REPO}/issues?state=open&per_page=100')
    statefile = STATE / 'handled.json'
    handled = json.loads(statefile.read_text()) if statefile.exists() else {}
    errors = []
    for item in items:
        key = str(item['number'])
        try:
            data = snapshot(item)
            fingerprint = digest(data)
            if handled.get(key) == fingerprint:
                continue
            log(f'Needs handling: #{key} {item["title"]}')
            if check:
                continue
            target, repo = workspace('item-' + key)
            (target / 'github-context.json').write_text(json.dumps(data, indent=2))
            receipt = agent('#' + key, item['title'], target, repo, f'''Handle fork item https://github.com/{REPO}/issues/{key}.
Read the full current issue/PR, comments, reviews and checks using gh; initial snapshot is in
{target}/github-context.json. You lead the work and may call Codex for implementation and independent
review. For an issue: investigate, fix reproducible bugs, add suitable tests and create a fork PR;
answer questions or ask for missing evidence in the issue.
When the issue is uncertain (unclear or unconfirmed root cause, a feature request or behaviour change
with several reasonable designs, a fix that needs a policy or config decision, or one that would
change existing behaviour), do NOT implement yet: think through the plausible causes and 2-3 concrete
implementation options with their trade-offs, post them in the issue and ask the reporter/maintainer
which direction to take or for the evidence needed to decide. That reply counts as handled; implement
once someone answers. For a PR: review correctness, regressions,
performance and tests; fix or request changes as appropriate, and merge when ready and verified.
You are authorized to comment, create/update/merge PRs and close resolved issues in THIS FORK.
Avoid duplicate fixes/PRs; check existing work first. Never claim hardware or visual verification
without evidence. A substantive response requesting required information counts as handled until
new activity. A transient tool/build/auth failure does not: record blocked instead for retry.
Before completing, re-read the item to catch changes that arrived during your work and address them.
Write {target}/receipt.json with {{"status":"completed","summary":"..."}} only after handling is complete;
otherwise use {{"status":"blocked","reason":"..."}}. Summarize actions and validation.
{RECEIPT_RULES}''')
            report_done('#' + key, item['title'], receipt, target)
            handled[key] = digest(snapshot(item))
            notify(f'Fork #{key} handled', item['title'])
            temp = statefile.with_suffix('.tmp')
            temp.write_text(json.dumps(handled, indent=2))
            temp.replace(statefile)
        except Transient as error:
            log(f'{key}: transient: {error}')
        except Exception as error:
            errors.append(f'#{key}: {error}')
            log(errors[-1])
    log(f'Checked {len(items)} open issues/PRs.')
    if errors:
        notify('Fork triage needs attention', '; '.join(errors), 'critical')
        raise RuntimeError('; '.join(errors))


def notifications(check):
    """Run triage as soon as GitHub reports activity on the fork, instead of waiting for the timer."""
    threads = paginate(f'repos/{REPO}/notifications?all=false&per_page=50')
    log(f'{len(threads)} unread fork notification(s).')
    if not threads or check:
        return
    for thread in threads:
        log(f"  {thread['reason']}: {thread['subject']['type']} {thread['subject']['title']}")
    try:
        triage(False)
    finally:
        # Failed items are retried by the regular triage timer, not every notification poll.
        for thread in threads:
            api(f"notifications/threads/{thread['id']}", '--method', 'PATCH')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('mode', choices=['sync', 'triage', 'notifications'])
    parser.add_argument('--check', action='store_true', help='Read-only discovery; never launch agents')
    args = parser.parse_args()
    MODE = args.mode + (' --check' if args.check else '')
    STATE.mkdir(parents=True, exist_ok=True)
    with (STATE / 'maintenance.lock').open('w') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            log('Another maintenance run is active; next timer will retry.')
            raise SystemExit(0)
        try:
            {'sync': sync, 'triage': triage, 'notifications': notifications}[args.mode](args.check)
        except Transient as error:
            log(f'TRANSIENT: {error}')
        except Exception as error:
            log(f'FAILED: {type(error).__name__}: {error}')
            if not REPORT['attention']:  # item failures are already listed
                report_attention(MODE + ' 运行失败', str(error))
            raise
        finally:
            report()
