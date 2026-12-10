# 126. Termux 8090 레거시 철수 (2026-12-10)

> 문제: 폰에 **두 개의 /talk 서버**가 공존했다.
> - 정본: APK(`chang.jkdesktop`)의 **in-process jkweb — 127.0.0.1:8091**
>   (docs/104 §5, `[jkdesk] chat HTTP in-process (:8091)`).
> - 레거시: Termux `~/JKENGINE/engine/buildterm/jkweb --port 8090`
>   (옛 승격 라인. `phone_promote.sh`/`phone_web_chat.sh`가 이 경로를 띄운다).
>
> 실측 사고: 갤러리 창의 클라이언트 cmdline이
> `/data/data/com.termux/.../buildterm/jkdesktop --client gallery` 였다 —
> Termux 쪽 서버가 살아 있으면 **어느 서버에 붙었는지에 따라** 상태(태그 배지·
> /talk·/shot)가 갈린다. 이 문서의 철수는 정본을 8091 하나로 만든다.

## 1. 도구 — `engine/tools/probes/phone_8090_audit.sh`

Termux 안에서 실행한다(ssh -p 8022 또는 Termux 앱 터미널):

```bash
bash ~/JKENGINE/engine/tools/probes/phone_8090_audit.sh           # 감사(읽기 전용)
bash ~/JKENGINE/engine/tools/probes/phone_8090_audit.sh --apply   # 철수까지
```

감사 항목:

1. **리스너** — `/proc/net/tcp{,6}`에서 :8090/:8091 LISTEN 소켓 → inode →
   `/proc/*/fd` 소유 pid(권한 밖이면 "pid=?" — APK 소유로 보는 것이 정상).
2. **buildterm 프로세스** — `buildterm/[j]kweb|jkdesktop|jkbridge` pgrep
   (docs/79 원존: toybox pgrep은 argv[0] basename 비교라 경로 패턴 브래킷 필수).
3. **자동기동 참조** — `~/.bashrc`·`~/.profile`·`~/.bash_profile`·
   `~/.termux/boot/*.sh`·`~/start-jk*.sh`·`~/bin/*`의 8090/jkweb/jkdesktop/
   jkbridge 행.
4. **buildterm 바이너리** — 존재/크기(지워도 ssh 빌드 산출물일 뿐, 이 스크립트는
   삭제하지 않는다 — 재빌드 시간 보존).

## 2. `--apply`의 정확한 동작 (사용자 승인 환경 변경)

- (a) **buildterm 경로 프로세스만** `kill`(TERM). APK·Termux 셸·다른 패키지
  무접촉. 1초 뒤 잔존 수를 다시 센다(고정 대기 아님 — 재확인 폴링 1회).
- (b) 자동기동 파일의 **활성 행만** `# [8090retire] ` 접두. 파일별
  `.bak.8090retire.<stamp>` 백업. 이미 주석인 행은 건드리지 않는다.
- (c) 철수 후 8090/8091 리스너를 다시 측정해 요약(정직 출력).
- 롤백: `mv <파일>.bak.8090retire.<stamp> <파일>` 후 재로그인.

**하지 않는 것**: `am force-stop com.termux`, Termux 패키지 제거, buildterm
디렉토리 삭제, APK 종료 — 앞의 둘은 사용자의 개발 환경을 파괴하고, 뒤의 둘은
정본/산출물이라 철수 대상이 아니다.

## 3. 검증 순서 (폰)

1. `--apply` 실행 → ":8090 리스너 없음 — 철수 완료".
2. APK를 DeX(display 2)로 실행:
   `am start --display 2 -n chang.jkdesktop/.MainActivity`.
3. `/shot`으로 화면 수확(폰은 `state` 안의 인프로세스 8091 — Termux 무관).
4. `/talk`에 `{"text":"오늘 정리해줘"}` / `{"text":"지난 7일 정리해줘"}` /
   `{"text":"정리 이력"}` POST → kind=`DaySummary`/`DaySummaryRange`/
   `DaySummaryHistory` 응답(이번 릴리스의 docs/124 leg).
5. 갤러리 클라 cmdline 확인 — `buildterm/`이 아니라 APK의 `libjkc.so`
   경로여야 한다.

## 3b. 실측 결과 (2026-12-10, 폰 연결 상태)

- 감사 첫 실행: Termux buildterm 프로세스 6개(서버 `--server` + 클라이언트
  gallery×3·files·taskbar) 발견, 자동기동 참조 0.
  → `--apply`로 6개 종료, 남은 buildterm 프로세스 0.
- **함정(실측)**: Termux 안에서 띄운 `./jkweb --port 8090`은 cmdline에
  "buildterm/"이 없어 `pgrep -f 'buildterm/[j]kweb'`을 빠져나갔다. 수정 =
  `/proc/<pid>/exe` 실경로로 판정(`proc_legacy`). 재실행에서 pid 5913을 잡아
  종료 → buildterm 프로세스 0.
- **함정(실측)**: Termux 쪽 `/proc/net/tcp`는 다른 UID(APK) 소켓이 보이지
  않는다("8091 리스너 없음" 오판). 포트의 권위 측정은 adb 셸:
  `adb shell "cat /proc/net/tcp /proc/net/tcp6 | grep -E ':1F9A|:1F9B'"`
  (8090=1F9A, 8091=1F9B). 철수 전 두 포트 모두 LISTEN(8090 uid 10004 =
  Termux, 8091 uid 10205 = APK), 철수 후 **8090만 소멸, 8091 유지** 확인.

## 4. 레거시 프로브

`phone_promote.sh`·`phone_web_chat.sh`는 Termux 8090 서버를 띄우는 옛
워크플로다. 이번 커밋에서 **본문은 무변**, 각 파일 헤더에 "레거시 — 폰 정본은
APK in-process :8091 (docs/126)" 표기만 추가했다. 이 파일들이 다시 8090을
띄우면 감사 스크립트가 잡는다.
