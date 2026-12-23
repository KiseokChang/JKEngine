// [2026-12-23 docs/131] 플랫폼 ACTION_VIEW 브리지 — 엔진 핸들러가 없는
// view 요청(이미지·문서·오디오 등)을 폰 기본 앱에 위임한다.
//  - http/https/content/content URI = 원문 그대로 Intent data.
//  - 로컬 경로 = FileProvider URI + FLAG_GRANT_READ_URI_PERMISSION
//    (Android 7+ file:// FileUriExposedException 회피).
package chang.jkdesktop;

import android.app.Activity;
import android.app.ActivityOptions;
import android.content.Context;
import android.content.Intent;
import android.hardware.display.DisplayManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.view.Display;

import androidx.core.content.FileProvider;

import java.io.File;

public final class ViewLauncher {
    private ViewLauncher() {}

    private static int pickDisplayId(Context ctx) {
        try {
            if (ctx instanceof Activity) {
                Display d = ((Activity) ctx).getWindowManager().getDefaultDisplay();
                if (d != null) return d.getDisplayId();
            }
        } catch (Throwable ignored) {
        }
        try {
            DisplayManager dm = (DisplayManager) ctx.getSystemService(
                    Context.DISPLAY_SERVICE);
            if (dm != null) {
                Display[] pres = dm.getDisplays(
                        DisplayManager.DISPLAY_CATEGORY_PRESENTATION);
                if (pres != null && pres.length > 0) return pres[0].getDisplayId();
            }
        } catch (Throwable ignored) {
        }
        return Display.DEFAULT_DISPLAY;
    }

    public static int open(Context ctx, String uri, String mime) {
        if (ctx == null) return 0;
        String u = uri == null ? "" : uri.trim();
        String type = mime == null ? "" : mime.trim();
        if (type.isEmpty()) type = "*/*";
        try {
            Intent i = new Intent(Intent.ACTION_VIEW);
            String lower = u.toLowerCase(java.util.Locale.ROOT);
            if (lower.startsWith("http://") || lower.startsWith("https://") ||
                lower.startsWith("content://")) {
                i.setDataAndType(Uri.parse(u), type);
            } else {
                String path = lower.startsWith("file://") ? u.substring(7) : u;
                File f = new File(path);
                Uri fu = FileProvider.getUriForFile(
                        ctx, ctx.getPackageName() + ".fileprovider", f);
                i.setDataAndType(fu, type);
                i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            }
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            Bundle opts = null;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                try {
                    opts = ActivityOptions.makeBasic()
                            .setLaunchDisplayId(pickDisplayId(ctx)).toBundle();
                } catch (Throwable ignored) {
                }
            }
            if (opts != null) ctx.startActivity(i, opts);
            else ctx.startActivity(i);
            android.util.Log.i("jkdesk", "view intent delivered: " + u + " type=" + type);
            return 1;
        } catch (Throwable t) {
            android.util.Log.w("jkdesk", "view intent failed: " + u + " " + t);
            return 0;
        }
    }
}
