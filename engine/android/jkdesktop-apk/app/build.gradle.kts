import java.util.Properties

// #126 스파이크-B — docs/101 §5 질문: "방향 B가 이 폰에서 실제로 되는가?"
// 핀은 jkapk 빌드 성립 원존(AGP 8.6.0 + Gradle 8.9 + NDK 28.2.13676358 +
// SDK cmake 3.22.1)을 승계 — 조달 재시험을 이 스파이크가 반복하지 않는다.
plugins {
    id("com.android.application") version "8.6.0"
}

// [2026-12-18 4순위] 정식 최적화 빌드 스위치 — 기본 = 저메모리(-O2 -g0,
// JKSelfTest -O1). `-PjkFullOpt=1` 이면 -O3 -g0 + JKSelfTest -O1 해제.
val fullOpt = (findProperty("jkFullOpt") as String?) == "1"

// [docs/127, 2026-12-10] 릴리스 서명 — keystore.properties(프로젝트 루트,
// .gitignore 대상)가 있으면 release 키, 없으면 debug 키 폴백 + 경고.
// 비밀번호·키 파일은 리포에 절대 커밋하지 않는다.
val keystorePropsFile = rootProject.file("keystore.properties")
val keystoreProps = Properties().apply {
    if (keystorePropsFile.exists()) {
        keystorePropsFile.inputStream().use { load(it) }
    }
}
if (!keystorePropsFile.exists()) {
    logger.warn(
        "WARNING: keystore.properties missing — release build will use the " +
        "debug signing key (not installable over a Play/secure release)."
    )
}

android {
    // [P0 — BuildConfig 필수 플래그(AGP 8.x 기본 off — 실측 오류 원문)]
    buildFeatures { buildConfig = true }
    namespace = "chang.jkdesktop"
    compileSdk = 35
    ndkVersion = "28.2.13676358"

    defaultConfig {
        applicationId = "chang.jkdesktop"
        minSdk = 28
        targetSdk = 34
        versionCode = 2
        versionName = "0.21"
        // [P0 수형 — docs/106 §1-8] 빌드 지문(스테일 APK 판별 원존):
        // git sha를 BuildConfig로 주입 — 실행본이 어느 커밋인지 물을 수 있다.
        val gitSha = try {
            providers.exec { commandLine("git", "rev-parse", "--short", "HEAD") }
                .standardOutput.asText.get().trim()
        } catch (e: Exception) { "unknown" }
        buildConfigField("String", "BUILD_SHA", "\"$gitSha\"")
        ndk {
            abiFilters += "arm64-v8a"
        }
        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DCMAKE_BUILD_TYPE=Release",
                    "-DANDROID_STL=c++_shared",  // [P1 — docs/106 §2-2] 모듈 SHARED 전환으로 c++_shared 필수
                    // nativeLibraryDir exec 계약 — 실행 파일을 lib*.so로 포장.
                    // useLegacyPackaging과 짝(아래 packaging 블록).
                    "-DJK_SPIKE_EXEC_PACK=ON",
                    // [2026-12-16 저메모리] NDK 기본 -g를 끄고(-g0) 최적화를 O3→O2.
                    // 디버그 정보가 clang/lld 메모리와 .so 크기를 크게 키운다.
                    "-DCMAKE_C_FLAGS_RELEASE=" +
                        (if (fullOpt) "-O3" else "-O2") + " -DNDEBUG -g0",
                    "-DCMAKE_CXX_FLAGS_RELEASE=" +
                        (if (fullOpt) "-O3" else "-O2") + " -DNDEBUG -g0",
                )
                // 저메모리 기본은 인자 불변(AGP CMake 해시 유지 — 증분 재사용).
                // -PjkFullOpt=1일 때만 JK_LEAN_BUILD=OFF로 JKSelfTest -O1 해제.
                if (fullOpt) arguments += "-DJK_LEAN_BUILD=OFF"
            }
        }
    }

    // debug signing(AOSP 기본 키스토어) — 사이드로드 전용.
    externalNativeBuild {
        cmake {
            path = file("src/main/jni/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    // [docs/127] 릴리스 서명 구성 — 속성 파일이 있을 때만 release 키 생성.
    signingConfigs {
        if (keystorePropsFile.exists()) {
            create("release") {
                storeFile = file(keystoreProps.getProperty("storeFile"))
                storePassword = keystoreProps.getProperty("storePassword")
                keyAlias = keystoreProps.getProperty("keyAlias")
                keyPassword = keystoreProps.getProperty("keyPassword")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false  // 리플렉션/스크립트 경계 유지(난독화 이월)
            signingConfig = if (keystorePropsFile.exists()) {
                signingConfigs.getByName("release")
            } else {
                signingConfigs.getByName("debug")
            }
        }
    }

    // [2026-12-16 저메모리] lint는 별도 대형 JVM/워커를 띄워 릴리스 빌드
    // 메모리 피크를 키운다 — 정적검사는 수동/별도 게이트로 이월.
    lint {
        checkReleaseBuilds = false
        abortOnError = false
    }

    packaging {
        // exec 계약: so를 압축하지 않고 실물 파일로 nativeLibraryDir에 풀린다
        // (W^X 우회 경유 — docs/101 §3에 근거, 이 실측이 그 문서의 열린 질문).
        jniLibs.useLegacyPackaging = true
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

dependencies {
    // [브라우저 T3 — androidx.webkit 봉입(플랜 2026-11-01 Task 3 — 통일 APK
    // 승계): 패시키(WebAuthn) opt-in + 원격 디버깅 경계. 패밀리 원존: 의존
    // 최소 규약 유지 — 이 의존은 브라우저 T3 유일].
    implementation("androidx.webkit:webkit:1.14.0")
    // [P2 2026-12-07] 객체 태그 검출기 — MediaPipe ObjectDetector
    // (EfficientDet-Lite0, assets/tag_efficientdet_lite0.tflite).
    implementation("com.google.mediapipe:tasks-vision:0.10.14")
}