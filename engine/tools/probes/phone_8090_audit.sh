#!/data/data/com.termux/files/usr/bin/bash
# phone_8090_audit.sh — Termux 8090 레거시 정리 감사/철수 (docs/126, 2026-12-10)
#
# 왜: 폰의 정본 /talk 경로는 **APK in-process jkweb(:8091)** 이다(docs/104).
# Termux 쪽 `buildterm/jkweb --port 8090`은 옛 승격 라인의 잔존 서버 — 같은
# 폰에서 두 서버가 살면 클라이언트가 어느 쪽에 붙었는지에 따라 상태가 갈린다
# (실측: gallery 클라 cmdline이 Termux buildterm 쪽으로 스폰).
#
# 이 스크립트는 **Termux 안에서** 실행한다(ssh -p 8022 … 혹은 Termux 앱 터미널):
#   bash ~/JKENGINE/engine/tools/probes/phone_8090_audit.sh          # 감사만
#   bash ~/JKENGINE/engine/tools/probes/phone_8090_audit.sh --apply  # 철수까지
#
# 안전 계약:
#  - 기본은 읽기 전용. --apply 없이는 아무것도 죽이지 않는다.
#  - --apply 는 (a) buildterm 경로의 jkweb/jkdesktop/jkbridge 프로세스만
#    종료하고 (b) ~/.bashrc·~/.profile·~/.termux/boot/*.sh 에서 8090/jkweb/
#    jkdesktop 을 참조하는 행을 주석 처리한다(파일별 .bak.8090retire 백업).
#  - APK(chang.jkdesktop)는 건드리지 않는다 — 정본 경로다.
#  - Termux 자체/다른 패키지는 건드리지 않는다.
set -u

APPLY=0
for a in "$@"; do
  case "$a" in
    --apply) APPLY=1 ;;
    -h|--help) sed -n '2,24p' "$0"; exit 0 ;;
    *) echo "unknown arg: $a (use --apply)"; exit 2 ;;
  esac
done

HOME_DIR="${HOME:-/data/data/com.termux/files/home}"
STAMP=$(date +%Y%m%d-%H%M%S)
say() { printf '%s\n' "$*"; }
hr()  { printf '%s\n' "------------------------------------------------------------"; }

# buildterm 산출물 프로세스 — **argv가 아니라 /proc/<pid>/exe 실경로**로 판정.
# 실측(2026-12-10): `./jkweb --port 8090`(cwd=buildterm) 형태는 cmdline에
# "buildterm/"이 없어 pgrep -f 'buildterm/[j]kweb'을 빠져나간다. 스크립트가
# 같은 cwd에서 띄운 jkweb이 대표 사례.
proc_legacy() {
  local d pid exe
  for d in /proc/[0-9]*; do
    pid=${d#/proc/}
    exe=$(readlink "$d/exe" 2>/dev/null) || continue
    case "$exe" in
      */JKENGINE/engine/buildterm/*) echo "$pid" ;;
    esac
  done
}

# /proc/net/tcp의 로컬 포트(hex) → pid 매핑(권한 밖 uid는 pid 없음).
port_listeners() { # $1 = decimal port
  local hex
  hex=$(printf '%04X' "$1")
  # 0A = LISTEN (tcp6도 본다 — loopback v6 bind 포함).
  cat /proc/net/tcp /proc/net/tcp6 2>/dev/null | awk -v p=":$hex" '
    $4 == "0A" && index($2, p) { print $10 }' | sort -u
}
inode_owner() { # $1 = socket inode
  local fd
  for fd in /proc/[0-9]*/fd/*; do
    # readlink 실패는 무시(권한/경합).
    if [ "$(readlink "$fd" 2>/dev/null)" = "socket:[$1]" ]; then
      local pid=${fd#/proc/}; pid=${pid%%/*}
      echo "$pid"; return 0
    fi
  done
  return 1
}

say "== 8090 레거시 감사 ($STAMP) =="
hr
say "[1] 리스너"
for port in 8090 8091; do
  inodes=$(port_listeners "$port")
  if [ -z "$inodes" ]; then
    say "  :$port  리스너 없음"
    continue
  fi
  for ino in $inodes; do
    pid=$(inode_owner "$ino" || true)
    if [ -n "${pid:-}" ] && [ -r "/proc/$pid/cmdline" ]; then
      cmd=$(tr '\0' ' ' <"/proc/$pid/cmdline" | cut -c1-200)
      say "  :$port  pid=$pid  cmd=$cmd"
    else
      say "  :$port  inode=$ino  pid=?(권한 밖 — APK 소유일 가능)"
    fi
  done
done
hr
say "[2] buildterm 프로세스 (exe 실경로 판정 — argv 형식 무관)"
found_proc=0
for pid in $(proc_legacy); do
  found_proc=1
  cmd=$(tr '\0' ' ' <"/proc/$pid/cmdline" 2>/dev/null | cut -c1-200)
  say "  pid=$pid  cmd=$cmd"
done
[ "$found_proc" = 0 ] && say "  없음"
hr
say "[3] 자동기동 참조 (8090|jkweb|jkdesktop|jkbridge)"
refs=0
for f in "$HOME_DIR/.bashrc" "$HOME_DIR/.profile" "$HOME_DIR/.bash_profile" \
         "$HOME_DIR/.termux/boot"/*.sh "$HOME_DIR"/start-jk*.sh "$HOME_DIR"/bin/*; do
  [ -f "$f" ] || continue
  hits=$(grep -nE '8090|jkweb|jkdesktop|jkbridge' "$f" 2>/dev/null || true)
  [ -z "$hits" ] && continue
  refs=1
  say "  $f"
  printf '%s\n' "$hits" | while IFS= read -r line; do say "    $line"; done
done
[ "$refs" = 0 ] && say "  참조 없음"
hr
say "[4] buildterm 바이너리"
ls -l "$HOME_DIR"/JKENGINE/engine/buildterm/jkweb \
      "$HOME_DIR"/JKENGINE/engine/buildterm/jkdesktop \
      "$HOME_DIR"/JKENGINE/engine/buildterm/jkbridge 2>/dev/null || say "  없음"
hr

if [ "$APPLY" = 0 ]; then
  say "감사 완료(읽기 전용). 철수하려면 --apply 로 다시 실행하세요."
  exit 0
fi

say "[적용] 레거시 철수 시작"
# (a) 프로세스 — exe가 buildterm 경로인 것만. APK·Termux 셸은 무접촉.
pids=$(proc_legacy)
if [ -n "$pids" ]; then
  say "  종료 대상 pid: $(echo $pids | tr '\n' ' ')"
  # shellcheck disable=SC2086
  kill $pids 2>/dev/null || true
fi
sleep 1
say "  남은 buildterm 프로세스: $(proc_legacy | wc -l)"

# (b) 자동기동 행 주석 처리(+백업). 파일당 1회 백업.
for f in "$HOME_DIR/.bashrc" "$HOME_DIR/.profile" "$HOME_DIR/.bash_profile" \
         "$HOME_DIR/.termux/boot"/*.sh; do
  [ -f "$f" ] || continue
  if grep -qE '8090|jkweb|jkdesktop|jkbridge' "$f" 2>/dev/null; then
    cp -p "$f" "$f.bak.8090retire.$STAMP" || { say "  백업 실패: $f — 건너뜀"; continue; }
    # 이미 주석인 행은 그대로 두고, 활성 행만 접두 주석.
    sed -i -E '/^[[:space:]]*#/! { /8090|jkweb|jkdesktop|jkbridge/ s/^/# [8090retire] / }' "$f"
    say "  주석 처리: $f (백업 $f.bak.8090retire.$STAMP)"
  fi
done

hr
say "[적용 후] 8090 리스너 재확인"
if [ -z "$(port_listeners 8090)" ]; then
  say "  :8090 리스너 없음 — 철수 완료"
else
  for ino in $(port_listeners 8090); do
    say "  :8090 잔존 inode=$ino (APK 소유라면 무관 — /shot 으로 8091 확인)"
  done
fi
say "[적용 후] 8091(정본 APK in-process) 리스너: $([ -n "$(port_listeners 8091)" ] && echo 있음 || echo 없음 — APK를 display 2로 실행하세요)"
say "완료. 열려 있던 Termux 셸은 재로그인 후에도 자동기동이 없다."
