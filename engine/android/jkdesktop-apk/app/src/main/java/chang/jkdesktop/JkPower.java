package chang.jkdesktop;

import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.BatteryManager;

/**
 * [2026-12-16 docs/128] 야간 벡터 배치 정책용 전원 상태 브리지.
 * 앱 UID로는 /sys/class/power_supply/battery/* 읽기가 SELinux로 막혀 있다
 * (실측 Permission denied) — BatteryManager API로만 충전/배터리를 얻는다.
 */
public class JkPower {
    private static Context sCtx;

    public static void init(Context ctx) {
        try {
            sCtx = ctx.getApplicationContext();
        } catch (Throwable t) {
            sCtx = null;
        }
    }

    /** "charging,pct" (예: "1,87"). 컨텍스트/서비스 부재 = ""(정직 실패). */
    public static String state() {
        if (sCtx == null) return "";
        try {
            BatteryManager bm =
                (BatteryManager) sCtx.getSystemService(Context.BATTERY_SERVICE);
            int cap = bm != null
                ? bm.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY) : -1;
            if (cap < 0) cap = 0;
            IntentFilter f = new IntentFilter(Intent.ACTION_BATTERY_CHANGED);
            Intent i = sCtx.registerReceiver(null, f);
            int status = i != null
                ? i.getIntExtra(BatteryManager.EXTRA_STATUS, -1) : -1;
            int plugged = i != null
                ? i.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) : 0;
            boolean charging = status == BatteryManager.BATTERY_STATUS_CHARGING
                || status == BatteryManager.BATTERY_STATUS_FULL || plugged != 0;
            return (charging ? "1" : "0") + "," + cap;
        } catch (Throwable t) {
            return "";
        }
    }
}
