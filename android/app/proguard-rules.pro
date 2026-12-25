# Preserve gomobile generated JNI glue and callback interfaces
-keep class go.** { *; }
-keep class com.arkepass.arkepassmobile.** { *; }
-keep interface com.arkepass.arkepassmobile.** { *; }
-keep class com.arkepass.companion.UsbEpmManager { *; }
-keep class com.arkepass.companion.GoBackendBridge { *; }
