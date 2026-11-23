// VideoPlayerActivity.java — 폰/DeX 동영상 재생기 (2026-11-15 시작, 2026-11-18 완성)
//
// 왜 이 방식인가: 데스크톱 vplayer(jkapp_vplayer)는 FFmpeg 의존이라 Android NDK
// 빌드에 아직 없다(CMake 주석 "vplayer 제외 — 스펙 §6 v2"). 그동안 "영상이 안
// 나온다"를 없애기 위해 **Android 기본 재생기(MediaPlayer/VideoView)** 로 위임한다
// — 오디오·코덱·자막을 플랫폼이 처리하고, 우리는 **어느 화면에 띄울지**와
// **조작 UI**를 책임진다.
//
// 계약(2026-11-18 사용자 판정 "재생화면만 있네요" 반영 — 컨트롤 신설):
//  - intent extra "path" = 재생할 파일(비었으면 최근 동영상 자동 선택)
//  - 기동 표면 = **셸이 떠 있는 디스플레이**(사용자가 누른 화면) → PRESENTATION → 기본
//  - 화면 꺼짐 방지 + 전체화면
//  - 상단 바: 파일명 · [목록] · [✕ 닫기]
//  - 하단 바: [▶/⏸] · 진행 바(드래그 탐색) · "00:03 / 00:06"
//  - 화면 탭 = 하단 바 표시/숨김, 끝나면 "다시 재생" 안내(창은 유지)
package chang.jkdesktop;

import android.app.Activity;
import android.app.ActivityOptions;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.hardware.display.DisplayManager;
import android.media.MediaPlayer;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Display;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.VideoView;

import java.io.File;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;

public final class VideoPlayerActivity extends Activity {
    private VideoView video;
    private FrameLayout rootView;
    private TextView hint;
    private TextView titleView;
    private TextView timeView;
    private Button playPause;
    private SeekBar seek;
    private LinearLayout bottomBar;
    private LinearLayout topBar;

    private MediaPlayer player;          // 배속 적용용(준비 시 확보)
    private Button speedBtn;
    private float speed = 1.0f;
    private static final float[] SPEEDS = {1.0f, 1.25f, 1.5f, 2.0f};
    private String resumeKey;            // 이어보기 키(경로/URI)
    private TextView subtitleView;       // 외부 자막(.srt) 표시
    private final List<long[]> cueSpan = new ArrayList<>();   // [start,end]
    private final List<String> cueText = new ArrayList<>();
    private TextView volumeOsd;           // 볼륨 OSD
    private boolean cropMode = false;     // false=맞춤(레터박스), true=채움(크롭)
    private List<File> playlist = new ArrayList<>();   // 최근 동영상 순서(다음/이전)
    private int playIndex = -1;
    private boolean autoNext = true;                    // 완료 시 다음 영상 자동 재생(prefs: video.autoNext)
    private String pendingPath;
    private boolean resumeTried;
    private boolean userSeeking = false;   // 드래그 중에는 진행 바를 덮어쓰지 않는다
    private final Handler ui = new Handler(Looper.getMainLooper());

    // [2026-11-21] 구두 재생 제어 진입점 — 살아 있는 재생기 1개를 약참조.
    private static java.lang.ref.WeakReference<VideoPlayerActivity> current =
            new java.lang.ref.WeakReference<>(null);

    // [2026-11-24] 상태판 표시용 재생 정보 — "제목|pos|dur" (재생기 없으면 "").
    public static String info() {
        final VideoPlayerActivity a = current.get();
        if (a == null || a.isFinishing() || a.video == null) return "";
        try {
            final String title = a.titleView != null ? a.titleView.getText().toString() : "";
            return title + "|" + a.video.getCurrentPosition() + "|" + a.video.getDuration();
        } catch (Exception e) {
            return "";
        }
    }

    public static int command(String cmd) {
        final VideoPlayerActivity a = current.get();
        if (a == null || a.isFinishing()) return 0;
        a.runOnUiThread(() -> {
            final String c = cmd == null ? "" : cmd;
            if (c.equals("play_pause")) a.togglePlay();
            else if (c.equals("next")) a.playNeighbor(1);
            else if (c.equals("prev")) a.playNeighbor(-1);
            else if (c.equals("stop") || c.equals("play_stop")) {
                a.video.pause();
                a.video.seekTo(0);
                a.syncPlayButton();
                a.updateTime();
            }
        });
        return 1;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        current = new java.lang.ref.WeakReference<>(this);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        rootView = new FrameLayout(this);
        rootView.setBackgroundColor(Color.BLACK);

        video = new VideoView(this);
        rootView.addView(video, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));

        hint = new TextView(this);
        hint.setTextColor(Color.WHITE);
        hint.setTextSize(18f);
        hint.setGravity(Gravity.CENTER);
        rootView.addView(hint, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.CENTER));

        subtitleView = new TextView(this);
        subtitleView.setTextColor(Color.WHITE);
        subtitleView.setTextSize(20f);
        subtitleView.setGravity(Gravity.CENTER);
        subtitleView.setShadowLayer(6f, 0f, 2f, Color.BLACK);
        FrameLayout.LayoutParams sp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM);
        sp.bottomMargin = dp(72);
        sp.leftMargin = dp(24);
        sp.rightMargin = dp(24);
        rootView.addView(subtitleView, sp);
        applySubtitleSize();
        applySubtitlePosition();

        volumeOsd = new TextView(this);
        volumeOsd.setTextColor(Color.WHITE);
        volumeOsd.setTextSize(20f);
        volumeOsd.setGravity(Gravity.CENTER);
        volumeOsd.setBackgroundColor(0xAA000000);
        volumeOsd.setPadding(dp(20), dp(10), dp(20), dp(10));
        volumeOsd.setVisibility(View.GONE);
        FrameLayout.LayoutParams vp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        vp.topMargin = dp(80);
        rootView.addView(volumeOsd, vp);

        // 상단 바 — 파일명 · 목록 · 닫기
        topBar = new LinearLayout(this);
        topBar.setOrientation(LinearLayout.HORIZONTAL);
        topBar.setBackgroundColor(0xAA000000);
        topBar.setPadding(dp(16), dp(10), dp(16), dp(10));

        titleView = new TextView(this);
        titleView.setTextColor(Color.WHITE);
        titleView.setTextSize(16f);
        titleView.setSingleLine(true);
        titleView.setEllipsize(android.text.TextUtils.TruncateAt.MIDDLE);
        topBar.addView(titleView, new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        Button prevBtn = barButton("이전");
        prevBtn.setOnClickListener(v -> playNeighbor(-1));
        topBar.addView(prevBtn);

        Button nextBtn = barButton("다음");
        nextBtn.setOnClickListener(v -> playNeighbor(1));
        topBar.addView(nextBtn);

        Button subPick = barButton("자막…");
        subPick.setOnClickListener(v -> pickSubtitleFile());
        topBar.addView(subPick);

        Button subPos = barButton(prefs().getBoolean("subTop", false) ? "자막↓" : "자막↑");
        subPos.setOnClickListener(v -> {
            final boolean top = !prefs().getBoolean("subTop", false);
            prefs().edit().putBoolean("subTop", top).apply();
            subPos.setText(top ? "자막↓" : "자막↑");
            applySubtitlePosition();
            android.util.Log.i("jkdesk", "subtitle pos=" + (top ? "top" : "bottom"));
        });
        topBar.addView(subPos);

        Button subToggle = barButton("자막끔");
        subToggle.setOnClickListener(v -> {
            final boolean on = !prefs().getBoolean("subOn", true);
            prefs().edit().putBoolean("subOn", on).apply();
            subToggle.setText(on ? "자막끔" : "자막켬");
            if (!on && subtitleView != null) subtitleView.setText("");
            android.util.Log.i("jkdesk", "subtitles " + (on ? "on" : "off"));
        });
        subToggle.setText(prefs().getBoolean("subOn", true) ? "자막끔" : "자막켬");
        topBar.addView(subToggle);

        Button cropBtn = barButton("맞춤");
        cropBtn.setOnClickListener(v -> {
            cropMode = !cropMode;
            cropBtn.setText(cropMode ? "채움" : "맞춤");
            applyCrop();
            android.util.Log.i("jkdesk", "video scaling " + (cropMode ? "crop" : "fit"));
        });
        topBar.addView(cropBtn);

        Button listBtn = barButton("목록");
        listBtn.setOnClickListener(v -> showPickDialog());
        topBar.addView(listBtn);

        Button close = barButton("닫기");
        close.setOnClickListener(v -> finish());
        topBar.addView(close);

        FrameLayout.LayoutParams tp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP);
        rootView.addView(topBar, tp);

        // 하단 바 — 재생/일시정지 · 진행 바 · 시간
        bottomBar = new LinearLayout(this);
        bottomBar.setOrientation(LinearLayout.HORIZONTAL);
        bottomBar.setGravity(Gravity.CENTER_VERTICAL);
        bottomBar.setBackgroundColor(0xAA000000);
        bottomBar.setPadding(dp(12), dp(8), dp(16), dp(8));

        playPause = barButton("일시정지");
        playPause.setOnClickListener(v -> togglePlay());
        bottomBar.addView(playPause);

        Button subBtn = barButton("가");
        subBtn.setOnClickListener(v -> cycleSubtitleSize());
        bottomBar.addView(subBtn);

        speedBtn = barButton("1.0x");
        speedBtn.setOnClickListener(v -> cycleSpeed());
        bottomBar.addView(speedBtn);

        seek = new SeekBar(this);
        seek.setMax(1000);
        seek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar sb, int progress, boolean fromUser) {
                if (!fromUser) return;
                final int dur = video.getDuration();
                if (dur > 0) {
                    video.seekTo((int) ((long) dur * progress / 1000));
                    updateTime();
                }
            }

            @Override
            public void onStartTrackingTouch(SeekBar sb) { userSeeking = true; }

            @Override
            public void onStopTrackingTouch(SeekBar sb) { userSeeking = false; }
        });
        bottomBar.addView(seek, new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        timeView = new TextView(this);
        timeView.setTextColor(Color.WHITE);
        timeView.setTextSize(14f);
        timeView.setPadding(dp(12), 0, 0, 0);
        timeView.setText("00:00 / 00:00");
        bottomBar.addView(timeView);

        FrameLayout.LayoutParams bp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM);
        rootView.addView(bottomBar, bp);

        // 화면 탭 = 컨트롤 표시/숨김(끝난 뒤에는 다시 재생).
        rootView.setOnClickListener(v -> {
            if (!video.isPlaying() && video.getDuration() > 0
                    && hint.getVisibility() == View.VISIBLE) {
                hint.setVisibility(View.GONE);
                video.seekTo(0);
                video.start();
                syncPlayButton();
                return;
            }
            toggleBars();
        });

        setContentView(rootView);

        autoNext = prefs().getBoolean("autoNext", true);
        pendingPath = getIntent() != null ? getIntent().getStringExtra("path") : null;
        if (pendingPath == null || pendingPath.isEmpty()) pendingPath = null;
        // [권한 UX 2026-11-15] 외부 저장소 접근이 없으면 MediaPlayer가 what=1로
        // 조용히 죽는다 → 이유와 설정 이동을 보여주고, 허용 후 돌아오면 자동 재시도.
        if (!hasStorageAccess()) {
            askStorageAccess();
            return;
        }
        startPending();
    }

    private int dp(int v) {
        return (int) (v * getResources().getDisplayMetrics().density);
    }

    private Button barButton(String label) {
        Button b = new Button(this);
        b.setText(label);
        b.setTextSize(15f);
        b.setAllCaps(false);
        b.setTextColor(Color.WHITE);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0x33FFFFFF);
        bg.setCornerRadius(dp(10));
        b.setBackground(bg);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, dp(40));
        lp.setMargins(dp(6), 0, 0, 0);
        b.setLayoutParams(lp);
        return b;
    }

    private void toggleBars() {
        final boolean show = topBar.getVisibility() != View.VISIBLE;
        topBar.setVisibility(show ? View.VISIBLE : View.GONE);
        bottomBar.setVisibility(show ? View.VISIBLE : View.GONE);
    }

    private void togglePlay() {
        if (video.isPlaying()) {
            video.pause();
            saveResume();   // [실측 2026-11-20] 일시정지 시점 저장 누락 — 재실행이 0ms로 떴다
        } else {
            video.start();
        }
        syncPlayButton();
        android.util.Log.i("jkdesk", "video " + (video.isPlaying() ? "play" : "pause") +
                " at " + video.getCurrentPosition() + "ms");
    }

    private void syncPlayButton() {
        if (playPause != null) playPause.setText(video.isPlaying() ? "일시정지" : "재생");
    }

    private static String fmt(int ms) {
        final int s = Math.max(0, ms / 1000);
        return String.format(Locale.US, "%02d:%02d", s / 60, s % 60);
    }

    private void updateTime() {
        if (timeView == null) return;
        final int dur = video.getDuration();
        timeView.setText(fmt(video.getCurrentPosition()) + " / " + fmt(dur));
        if (!userSeeking && dur > 0) {
            final int p = (int) ((long) video.getCurrentPosition() * 1000 / dur);
            seek.setProgress(Math.max(0, Math.min(1000, p)));
        }
    }

    // 0.5초 틱 — 진행 바·시간 갱신(정지 상태면 갱신만, 비용 국소).
    private final Runnable tick = new Runnable() {
        @Override
        public void run() {
            if (!isFinishing()) {
                updateTime();
                updateSubtitle();
                syncPlayButton();
                ui.postDelayed(this, 500);
            }
        }
    };

    private boolean hasStorageAccess() {
        if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.R) {
            return android.os.Environment.isExternalStorageManager();
        }
        return checkSelfPermission(android.Manifest.permission.READ_EXTERNAL_STORAGE)
                == android.content.pm.PackageManager.PERMISSION_GRANTED;
    }

    private void askStorageAccess() {
        hint.setText("동영상을 열려면 파일 접근 권한이 필요합니다.");
        AlertDialog.Builder b = new AlertDialog.Builder(this);
        b.setTitle("파일 접근 권한");
        b.setMessage("동영상을 읽으려면 \"모든 파일 접근\" 권한이 필요합니다.\n"
                + "설정에서 Jkdesktop을 허용한 뒤 이 화면으로 돌아오면 자동으로 재생합니다.");
        b.setPositiveButton("설정 열기", (d, w) -> {
            resumeTried = true;
            try {
                startActivity(new Intent(
                        android.provider.Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName())));
            } catch (Exception e) {
                try {
                    startActivity(new Intent(
                            android.provider.Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
                } catch (Exception e2) {
                    android.util.Log.e("jkdesk", "storage settings failed", e2);
                }
            }
        });
        b.setNegativeButton("닫기", (d, w) -> finish());
        b.show();
        android.util.Log.i("jkdesk", "video: storage permission required");
    }

    // [2026-11-20] 단일 인스턴스 계약 — 재실행은 새 액티비티가 아니라 **경로 전환**.
    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        String p = intent != null ? intent.getStringExtra("path") : null;
        if (p == null || p.isEmpty()) p = null;
        pendingPath = p;
        if (hasStorageAccess()) startPending();
        android.util.Log.i("jkdesk", "video new intent: " + (p == null ? "(latest)" : p));
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (resumeTried && hasStorageAccess()) {
            resumeTried = false;
            startPending();
        }
        ui.removeCallbacks(tick);
        ui.post(tick);
    }

    @Override
    protected void onPause() {
        super.onPause();
        ui.removeCallbacks(tick);
        saveResume();
        if (video != null && video.isPlaying()) video.pause();
        syncPlayButton();
    }

    private void startPending() {
        String path = pendingPath != null ? pendingPath : pickLatestVideo();
        if (path == null) {
            hint.setText("재생할 동영상이 없습니다\n(Download/Movies 폴더에 영상을 넣어 주세요)");
            return;
        }
        pendingPath = path;
        open(path);
    }

    private void open(String path) {
        openUri(Uri.fromFile(new File(path)), new File(path).getName());
    }

    private void openUri(Uri uri, String displayName) {
        final String shown = displayName;
        saveResume();                 // 이전 영상 위치 보존(전환)
        resumeKey = uri.toString();
        if ("file".equals(uri.getScheme()) && uri.getPath() != null) {
            playlist = listVideos();
            playIndex = -1;
            for (int i = 0; i < playlist.size(); ++i) {
                if (playlist.get(i).getAbsolutePath().equals(uri.getPath())) { playIndex = i; break; }
            }
        }
        hint.setText("여는 중: " + displayName);
        hint.setVisibility(View.VISIBLE);
        if (titleView != null) titleView.setText(displayName);
        loadSubtitlesFor(uri);
        video.setVideoURI(uri);
        video.setOnPreparedListener((MediaPlayer mp) -> {
            player = mp;
            hint.setVisibility(View.GONE);
            final int resumeAt = loadResume();
            if (resumeAt > 3000) {
                video.seekTo(resumeAt);
                android.util.Log.i("jkdesk", "video resume at " + resumeAt + "ms");
            }
            video.start();
            applySpeed();
            applyCrop();
            syncPlayButton();
            updateTime();
            android.util.Log.i("jkdesk", "video playing: " + shown +
                    " size=" + mp.getVideoWidth() + "x" + mp.getVideoHeight() +
                    " dur=" + mp.getDuration() + "ms");
        });
        video.setOnErrorListener((mp, what, extra) -> {
            hint.setText("재생 실패 (code " + what + "/" + extra + ")\n" + shown);
            hint.setVisibility(View.VISIBLE);
            android.util.Log.e("jkdesk",
                    "video error what=" + what + " extra=" + extra + " " + shown);
            return true;
        });
        // [2026-11-18] 완료 = 창 유지 + 안내(탭하면 처음부터). 컨트롤은 그대로 남는다.
        video.setOnCompletionListener(mp -> {
            android.util.Log.i("jkdesk", "video ended: " + shown);
            prefs().edit().remove("pos:" + resumeKey).apply();   // 끝 = 처음부터
            // [2026-11-21] 재생목록 자동 다음 — TV 시청 leg. 다음이 있으면 전환하고
            // 안내 문구는 띄우지 않는다(전환 실패 시에만 안내).
            if (autoNext) {
                final int before = playIndex;
                playNextIfAny();
                if (playIndex != before) {
                    syncPlayButton();
                    updateTime();
                    return;
                }
            }
            hint.setText("재생이 끝났습니다\n화면을 누르면 다시 재생합니다");
            hint.setVisibility(View.VISIBLE);
            syncPlayButton();
            updateTime();
        });
    }

    // [2026-11-18 사용자 판정 "목록 기능에서 파일 선택해야 하는 거 아닌가요?"]
    // 목록 = ① 기기 파일 선택(시스템 문서 선택기, video/*) + ② 최근 동영상 빠른 선택.
    private static final int REQ_PICK_FILE = 1001;
    private static final int REQ_PICK_SUB = 1002;   // [2026-11-24] 자막 파일 선택

    private void showPickDialog() {
        final List<File> files = listVideos();
        final String[] names = new String[files.size() + 2];
        names[0] = "다른 파일 선택… (기기 둘러보기)";
        // [2026-11-21] 자동 다음 토글 — 켜면 완주 시 다음 영상, 끄면 안내 후 정지.
        names[1] = "자동 다음: " + (autoNext ? "켜짐 (누르면 끔)" : "꺼짐 (누르면 켬)");
        for (int i = 0; i < files.size(); ++i) {
            names[i + 2] = files.get(i).getName();
        }
        new AlertDialog.Builder(this)
                .setTitle("동영상 선택")
                .setItems(names, (d, which) -> {
                    if (which == 0) {
                        pickWithSystemChooser();
                    } else if (which == 1) {
                        autoNext = !autoNext;
                        prefs().edit().putBoolean("autoNext", autoNext).apply();
                        android.util.Log.i("jkdesk", "auto-next=" + autoNext);
                    } else {
                        open(files.get(which - 2).getAbsolutePath());
                    }
                })
                .setNegativeButton("닫기", null)
                .show();
    }

    // [2026-11-20] 외부 자막(.srt) — 영상과 같은 이름의 파일을 자동으로 읽는다.
    // SRT 파서는 최소 구현(번호/타임코드/본문, 빈 줄 구분) — 실패는 조용히 무시.
    // content:// 자막 — InputStream으로 읽어 같은 파서에 넣는다.
    private void loadSubtitlesFromUri(Uri uri) {
        cueSpan.clear();
        cueText.clear();
        if (subtitleView != null) subtitleView.setText("");
        try {
            java.io.InputStream is = getContentResolver().openInputStream(uri);
            if (is == null) return;
            parseSubtitleStream(new java.io.InputStreamReader(is, "UTF-8"));
            is.close();
            prefs().edit().putBoolean("subOn", true).apply();
            android.util.Log.i("jkdesk", "subtitles loaded(uri): cues=" + cueText.size());
        } catch (Exception e) {
            android.util.Log.w("jkdesk", "subtitle uri load failed: " + e);
        }
    }

    // 공통 SRT/VTT 파서 — 파일(InputStreamReader)과 content URI가 공유한다.
    private void parseSubtitleStream(java.io.Reader in) throws java.io.IOException {
        java.io.BufferedReader r = new java.io.BufferedReader(in);
        String line;
        long start = -1, end = -1;
        StringBuilder body = new StringBuilder();
        while ((line = r.readLine()) != null) {
            line = line.trim();
            if (line.isEmpty() || line.equals("WEBVTT")) {
                if (start >= 0 && end > start && body.length() > 0) {
                    cueSpan.add(new long[]{start, end});
                    cueText.add(body.toString().trim());
                }
                start = end = -1;
                body.setLength(0);
                continue;
            }
            if (line.matches("\\d+")) continue;          // SRT 번호 행
            if (line.contains("-->")) {
                String[] parts = line.split("-->");
                start = parseCueTime(parts[0].trim());
                end = parseCueTime(parts[1].trim().split(" ")[0]);
                continue;
            }
            if (start >= 0) {
                if (body.length() > 0) body.append(' ');
                body.append(line);
            }
        }
        if (start >= 0 && end > start && body.length() > 0) {
            cueSpan.add(new long[]{start, end});
            cueText.add(body.toString().trim());
        }
    }

    private void loadSubtitlesFor(Uri uri) {
        cueSpan.clear();
        cueText.clear();
        if (subtitleView != null) subtitleView.setText("");
        if (uri == null || !"file".equals(uri.getScheme())) return;
        final String path = uri.getPath();
        if (path == null) return;
        final String base = path.contains(".") ? path.substring(0, path.lastIndexOf('.')) : path;
        File f = new File(base + ".srt");
        if (!f.isFile()) f = new File(base + ".vtt");
        if (!f.isFile()) return;
        try {
            parseSubtitleStream(new java.io.InputStreamReader(
                    new java.io.FileInputStream(f), "UTF-8"));
            android.util.Log.i("jkdesk", "subtitles loaded: " + f.getName() +
                    " cues=" + cueText.size());
        } catch (Exception e) {
            android.util.Log.w("jkdesk", "subtitle load failed: " + e);
        }
    }

    private static long parseCueTime(String hms) {
        // "00:00:01,500" / "00:00:01.500"
        try {
            String t = hms.replace(',', '.').replace(';', '.');
            String[] a = t.split(":");
            if (a.length != 3) return -1;
            double h = Double.parseDouble(a[0]);
            double m = Double.parseDouble(a[1]);
            double sec = Double.parseDouble(a[2]);
            return (long) ((h * 3600 + m * 60 + sec) * 1000.0);
        } catch (Exception e) {
            android.util.Log.w("jkdesk", "subtitle cue parse failed: " + hms);
            return -1;
        }
    }

    private void updateSubtitle() {
        if (subtitleView == null || cueText.isEmpty()) return;
        if (!prefs().getBoolean("subOn", true)) {
            if (subtitleView.getText().length() > 0) subtitleView.setText("");
            return;
        }
        final int pos = video.getCurrentPosition();
        String show = "";
        for (int i = 0; i < cueSpan.size(); ++i) {
            long[] sp = cueSpan.get(i);
            if (pos >= sp[0] && pos <= sp[1]) {
                show = cueText.get(i);
                break;
            }
        }
        if (!subtitleView.getText().toString().equals(show)) subtitleView.setText(show);
    }

    // [2026-11-20] 자막 크기 순환(가) — 16/20/24/28sp, prefs에 기억.
    private static final float[] SUB_SIZES = {16f, 20f, 24f, 28f};

    // [2026-11-24] 자막 위치(위/아래) — TV에서 화면 아래 가림/시선 취향 대응.
    private void applySubtitlePosition() {
        if (subtitleView == null) return;
        final android.widget.FrameLayout.LayoutParams lp =
                (android.widget.FrameLayout.LayoutParams) subtitleView.getLayoutParams();
        if (lp == null) return;
        final boolean top = prefs().getBoolean("subTop", false);
        lp.gravity = top ? (Gravity.TOP | Gravity.CENTER_HORIZONTAL)
                         : Gravity.BOTTOM;
        lp.topMargin = top ? dp(96) : 0;
        lp.bottomMargin = top ? 0 : dp(72);
        subtitleView.setLayoutParams(lp);
    }

    private void applySubtitleSize() {
        if (subtitleView == null) return;
        final float size = prefs().getFloat("subSize", 20f);
        subtitleView.setTextSize(size);
    }

    private void cycleSubtitleSize() {
        final float cur = prefs().getFloat("subSize", 20f);
        int idx = 0;
        for (int i = 0; i < SUB_SIZES.length; ++i) {
            if (Math.abs(SUB_SIZES[i] - cur) < 0.1f) { idx = i; break; }
        }
        final float next = SUB_SIZES[(idx + 1) % SUB_SIZES.length];
        prefs().edit().putFloat("subSize", next).apply();
        applySubtitleSize();
        android.util.Log.i("jkdesk", "subtitle size=" + next);
    }

    // [2026-11-20] 이어보기 — 영상별 마지막 위치(3초~끝-5초 구간만) 기억.
    private android.content.SharedPreferences prefs() {
        return getSharedPreferences("video", MODE_PRIVATE);
    }

    private void saveResume() {
        if (resumeKey == null || video == null) return;
        final int pos = video.getCurrentPosition();
        final int dur = video.getDuration();
        // [실측 2026-11-20] 종전 끝 경계 dur-5000은 6초 클립에서 창이 비어
        // (저장 구간 3s..dur-5s = 1s) 아무것도 저장되지 않았다 → 끝 1초만 제외.
        if (dur > 0 && pos > 3000 && pos < dur - 1000) {
            prefs().edit().putInt("pos:" + resumeKey, pos).apply();
        } else if (dur > 0 && pos >= dur - 1000) {
            prefs().edit().remove("pos:" + resumeKey).apply();   // 끝까지 봤다
        }
    }

    private int loadResume() {
        return resumeKey == null ? 0 : prefs().getInt("pos:" + resumeKey, 0);
    }

    // [2026-11-20] 배속 — 1.0 → 1.25 → 1.5 → 2.0 순환(MediaPlayer.setPlaybackParams).
    private void cycleSpeed() {
        int idx = 0;
        for (int i = 0; i < SPEEDS.length; ++i) {
            if (Math.abs(SPEEDS[i] - speed) < 0.01f) { idx = i; break; }
        }
        speed = SPEEDS[(idx + 1) % SPEEDS.length];
        applySpeed();
    }

    private void applySpeed() {
        speedBtn.setText(String.format(Locale.US, "%.2fx", speed)
                .replace(".00x", ".0x").replace("0x", "x"));
        if (player == null) return;
        if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.M) {
            try {
                android.media.PlaybackParams pp = player.getPlaybackParams();
                pp.setSpeed(speed);
                player.setPlaybackParams(pp);
            } catch (Exception e) {
                android.util.Log.w("jkdesk", "speed apply failed: " + e);
            }
        }
    }

    // [2026-11-21] 볼륨 OSD — 리모컨/키로 조절할 때 화면에 퍼센트 표시.
    private void showVolumeOsd() {
        try {
            android.media.AudioManager am = (android.media.AudioManager)
                    getSystemService(Context.AUDIO_SERVICE);
            if (am == null || volumeOsd == null) return;
            final int cur = am.getStreamVolume(android.media.AudioManager.STREAM_MUSIC);
            final int max = Math.max(1,
                    am.getStreamMaxVolume(android.media.AudioManager.STREAM_MUSIC));
            final int pct = cur * 100 / max;
            volumeOsd.setText("볼륨 " + pct + "%");
            volumeOsd.setVisibility(View.VISIBLE);
            ui.removeCallbacks(hideOsd);
            ui.postDelayed(hideOsd, 1500);
            android.util.Log.i("jkdesk", "volume " + pct + "%");
        } catch (Exception e) {
            android.util.Log.w("jkdesk", "volume osd failed: " + e);
        }
    }

    private final Runnable hideOsd = () -> {
        if (volumeOsd != null) volumeOsd.setVisibility(View.GONE);
    };

    // [2026-11-21] 화면 비율 — 맞춤(레터박스) / 채움(크롭): MediaPlayer 스케일 모드.
    private void applyCrop() {
        if (player == null) return;
        try {
            player.setVideoScalingMode(cropMode
                    ? MediaPlayer.VIDEO_SCALING_MODE_SCALE_TO_FIT_WITH_CROPPING
                    : MediaPlayer.VIDEO_SCALING_MODE_SCALE_TO_FIT);
        } catch (Exception e) {
            android.util.Log.w("jkdesk", "scaling failed: " + e);
        }
    }

    // [2026-11-21] 재생목록 — 목록(Movies/Download/DCIM 최신순)에서 다음/이전으로
    // 넘어간다. 완료 시 autoNext면 자동으로 다음 영상(TV 시청 leg).
    private void refreshPlaylist() {
        playlist = listVideos();
        playIndex = -1;
        if (pendingPath != null) {
            for (int i = 0; i < playlist.size(); ++i) {
                if (playlist.get(i).getAbsolutePath().equals(pendingPath)) {
                    playIndex = i;
                    break;
                }
            }
        }
    }

    private void playNeighbor(int delta) {
        refreshPlaylist();
        if (playlist.isEmpty()) return;
        if (playIndex < 0) playIndex = 0;
        final int n = playlist.size();
        playIndex = ((playIndex + delta) % n + n) % n;
        final File f = playlist.get(playIndex);
        android.util.Log.i("jkdesk", "video neighbor " + (delta > 0 ? "next:" : "prev:") +
                f.getName());
        open(f.getAbsolutePath());
    }

    private void playNextIfAny() {
        refreshPlaylist();
        if (playlist.size() < 2 || playIndex < 0) return;
        final int n = playlist.size();
        // [실측 2026-11-21] 같은 파일이 '다음'으로 다시 잡혀 한 영상이 반복됐다
        // (mtime 동률 시 정렬 순서 불안정) → 현재 파일과 같으면 한 칸 더 전진.
        final String cur = resumeKey != null && resumeKey.startsWith("file://")
                ? resumeKey.substring("file://".length()) : null;
        for (int step = 0; step < n; ++step) {
            playIndex = (playIndex + 1) % n;
            final File cand = playlist.get(playIndex);
            if (n == 1 || cur == null || !cand.getAbsolutePath().equals(cur)) break;
        }
        final File f = playlist.get(playIndex);
        android.util.Log.i("jkdesk", "video auto-next: " + f.getName());
        open(f.getAbsolutePath());
    }

    // [2026-11-24] 자막 파일 직접 선택(.srt/.vtt) — 영상과 이름이 달라도 붙인다.
    private void pickSubtitleFile() {
        try {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            startActivityForResult(i, REQ_PICK_SUB);
        } catch (Exception e) {
            android.util.Log.w("jkdesk", "subtitle picker failed: " + e);
            hint.setText("자막 선택기를 열 수 없습니다");
            hint.setVisibility(View.VISIBLE);
        }
    }

    // 시스템 문서 선택기 — 다운로드/드라이브/문서 앱 포함. content:// URI 그대로 재생.
    private void pickWithSystemChooser() {
        try {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("video/*");
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            startActivityForResult(i, REQ_PICK_FILE);
        } catch (Exception e) {
            android.util.Log.e("jkdesk", "file chooser failed", e);
            hint.setText("파일 선택기를 열 수 없습니다");
            hint.setVisibility(View.VISIBLE);
        }
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null) return;
        if (requestCode == REQ_PICK_SUB) {
            final Uri su = data.getData();
            if (su != null) {
                loadSubtitlesFromUri(su);
                android.util.Log.i("jkdesk", "subtitle file picked: " + su);
            }
            return;
        }
        if (requestCode != REQ_PICK_FILE) return;
        final Uri uri = data.getData();
        if (uri == null) return;
        try {
            getContentResolver().takePersistableUriPermission(
                    uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (Exception ignored) {
        }
        String name = uri.getLastPathSegment();
        if (name == null || name.isEmpty()) name = "선택한 동영상";
        openUri(uri, name);
    }

    private List<File> listVideos() {
        String[] dirs = { "/sdcard/Movies", "/sdcard/Download", "/sdcard/DCIM/Camera" };
        String[] exts = { ".mp4", ".mkv", ".webm", ".m4v", ".3gp" };
        List<File> out = new ArrayList<>();
        for (String d : dirs) {
            File[] files = new File(d).listFiles();
            if (files == null) continue;
            for (File f : files) {
                if (!f.isFile()) continue;
                String n = f.getName().toLowerCase(Locale.US);
                for (String e : exts) {
                    if (n.endsWith(e)) {
                        out.add(f);
                        break;
                    }
                }
            }
        }
        out.sort(Comparator.comparingLong(File::lastModified).reversed());
        return out;
    }

    // 최근 동영상 자동 선택 — Movies/Download/DCIM 순, 디렉터리별 최신.
    private String pickLatestVideo() {
        List<File> all = listVideos();
        return all.isEmpty() ? null : all.get(0).getAbsolutePath();
    }

    // [2026-11-20] TV 리모컨(D-패드) 지원 — 선택 포커스 없이도 조작되게.
    //   중앙/확인 = 재생·일시정지, 좌/우 = ∓10초, 미디어 키 = 재생·일시정지.
    private void seekBy(int deltaMs) {
        if (video == null) return;
        final int dur = video.getDuration();
        if (dur <= 0) return;
        int pos = video.getCurrentPosition() + deltaMs;
        pos = Math.max(0, Math.min(dur - 1000, pos));
        video.seekTo(pos);
        updateTime();
    }

    @Override
    public boolean onKeyDown(int keyCode, android.view.KeyEvent event) {
        switch (keyCode) {
            case android.view.KeyEvent.KEYCODE_DPAD_CENTER:
            case android.view.KeyEvent.KEYCODE_ENTER:
            case android.view.KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE:
                togglePlay();
                return true;
            case android.view.KeyEvent.KEYCODE_VOLUME_UP:
            case android.view.KeyEvent.KEYCODE_VOLUME_DOWN: {
                android.media.AudioManager am = (android.media.AudioManager)
                        getSystemService(Context.AUDIO_SERVICE);
                if (am != null) {
                    am.adjustStreamVolume(android.media.AudioManager.STREAM_MUSIC,
                            keyCode == android.view.KeyEvent.KEYCODE_VOLUME_UP
                                    ? android.media.AudioManager.ADJUST_RAISE
                                    : android.media.AudioManager.ADJUST_LOWER,
                            0);
                    showVolumeOsd();
                    return true;
                }
                return super.onKeyDown(keyCode, event);
            }
            case android.view.KeyEvent.KEYCODE_DPAD_LEFT:
            case android.view.KeyEvent.KEYCODE_MEDIA_REWIND:
                seekBy(-10000);
                return true;
            case android.view.KeyEvent.KEYCODE_DPAD_RIGHT:
            case android.view.KeyEvent.KEYCODE_MEDIA_FAST_FORWARD:
                seekBy(10000);
                return true;
            default:
                return super.onKeyDown(keyCode, event);
        }
    }

    @Override
    protected void onDestroy() {
        if (current.get() == this) current = new java.lang.ref.WeakReference<>(null);
        ui.removeCallbacksAndMessages(null);
        super.onDestroy();
    }

    // [2026-11-18 사용자 지적] "폰 화면에는 일부러 안 띄웁니다"는 잘못된 설명이었다.
    // 실제 동작은 첫 비기본/PRESENTATION 후보로 **가상 Desktop(display 16)** 을 골라
    // 아무도 안 보는 화면에 그리는 것이었다(실측 로그: video launch display=16).
    // 정본 = **사용자가 누른 화면과 같은 디스플레이**(셸 액티비티의 디스플레이).
    private static int pickDisplayId(Context ctx) {
        try {
            if (ctx instanceof Activity) {
                Display d = ((Activity) ctx).getWindowManager().getDefaultDisplay();
                if (d != null) return d.getDisplayId();
            }
        } catch (Throwable t) {
            android.util.Log.w("jkdesk", "video pickDisplay: shell display failed: " + t);
        }
        try {
            DisplayManager dm = (DisplayManager) ctx.getSystemService(
                    Context.DISPLAY_SERVICE);
            if (dm != null) {
                Display[] pres = dm.getDisplays(
                        DisplayManager.DISPLAY_CATEGORY_PRESENTATION);
                if (pres != null && pres.length > 0) return pres[0].getDisplayId();
            }
        } catch (Throwable t) {
            android.util.Log.w("jkdesk", "video pickDisplay: presentation failed: " + t);
        }
        return Display.DEFAULT_DISPLAY;
    }

    // 외부(셸 런처/JNI 훅/오버레이)에서 부르는 진입점. path 빈 문자열 = 최신 동영상.
    static void launchFrom(Context ctx, String path) {
        try {
            Intent i = new Intent(ctx, VideoPlayerActivity.class);
            i.putExtra("path", path == null ? "" : path);
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK
                    | Intent.FLAG_ACTIVITY_SINGLE_TOP
                    | Intent.FLAG_ACTIVITY_CLEAR_TOP);
            final int displayId = pickDisplayId(ctx);
            android.util.Log.i("jkdesk", "video launch display=" + displayId);
            Bundle opts = ActivityOptions.makeBasic()
                    .setLaunchDisplayId(displayId).toBundle();
            ctx.startActivity(i, opts);
        } catch (Exception e) {
            android.util.Log.e("jkdesk", "video launch failed", e);
        }
    }
}
