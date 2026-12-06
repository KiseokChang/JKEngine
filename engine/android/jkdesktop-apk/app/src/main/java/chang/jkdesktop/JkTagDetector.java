package chang.jkdesktop;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.util.Log;

import com.google.mediapipe.framework.image.BitmapImageBuilder;
import com.google.mediapipe.framework.image.MPImage;
import com.google.mediapipe.tasks.components.containers.Category;
import com.google.mediapipe.tasks.components.containers.Detection;
import com.google.mediapipe.tasks.core.BaseOptions;
import com.google.mediapipe.tasks.vision.core.RunningMode;
import com.google.mediapipe.tasks.vision.objectdetector.ObjectDetector;
import com.google.mediapipe.tasks.vision.objectdetector.ObjectDetectorResult;

import java.util.Locale;
import java.util.Set;
import java.util.TreeSet;

// P2 (2026-12-07): on-device object tags for the media index.
// Called from the native scan tag worker via JkDetectTags (JNI).
// Returns a comma-separated, lowercase, sorted COCO label list ("" = no tags),
// or null when the detector cannot run (failure — the caller retries later).
public final class JkTagDetector {
    private static final String TAG = "JkTagDetector";
    private static final float kScoreThreshold = 0.30f;

    private static Context appContext;
    private static ObjectDetector detector;
    private static boolean loggedFirstResult = false;

    private JkTagDetector() {}

    // MainActivity.onCreate에서 1회 — MediaPipe가 Application Context를 요구한다.
    public static synchronized void init(Context context) {
        if (context != null && appContext == null) {
            appContext = context.getApplicationContext();
        }
        Log.i(TAG, "init context=" + (appContext != null));
    }

    public static synchronized String detectTags(String path) {
        if (appContext == null) {
            Log.w(TAG, "detect without context");
            return null;  // init 누락 = 정직 실패
        }
        try {
            if (detector == null) {
                BaseOptions base = BaseOptions.builder()
                        .setModelAssetPath("tag_efficientdet_lite0.tflite")
                        .build();
                ObjectDetector.ObjectDetectorOptions options =
                        ObjectDetector.ObjectDetectorOptions.builder()
                                .setBaseOptions(base)
                                .setScoreThreshold(kScoreThreshold)
                                .setMaxResults(20)
                                .setRunningMode(RunningMode.IMAGE)
                                .build();
                detector = ObjectDetector.createFromOptions(appContext, options);
                Log.i(TAG, "detector created");
            }
            Bitmap bitmap = BitmapFactory.decodeFile(path);
            if (bitmap == null) {
                Log.w(TAG, "decode failed: " + path);
                return null;  // 읽기 실패 = 재시도 여지
            }
            MPImage image = new BitmapImageBuilder(bitmap).build();
            ObjectDetectorResult result = detector.detect(image);
            Set<String> labels = new TreeSet<>();
            for (Detection d : result.detections()) {
                for (Category c : d.categories()) {
                    if (c.score() >= kScoreThreshold && c.categoryName() != null) {
                        labels.add(c.categoryName().toLowerCase(Locale.ROOT));
                    }
                }
            }
            StringBuilder sb = new StringBuilder();
            for (String label : labels) {
                if (sb.length() > 0) sb.append(',');
                sb.append(label);
            }
            if (!loggedFirstResult) {
                loggedFirstResult = true;
                Log.i(TAG, "first result labels=" + labels.size() + " [" + sb + "]");
            }
            return sb.toString();
        } catch (Throwable t) {
            Log.w(TAG, "detect failed: " + t);
            return null;
        }
    }
}
