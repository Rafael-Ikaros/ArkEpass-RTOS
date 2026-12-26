# Preserve gomobile core runtime & JNI glue (looked up by name from libgojni.so)
-keep class go.** { *; }
-keep interface go.** { *; }
-keep class * implements go.Seq$Proxy { *; }
-keep class * implements go.Seq$GoObject { *; }
-keep class * implements go.Seq$Object { *; }

# Preserve gomobile generated bindings for tools/flasher_gui/mobile
-keep class com.arkepass.arkepassmobile.** { *; }
-keep interface com.arkepass.arkepassmobile.** { *; }

# Preserve Kotlin/Java implementations & SAM lambdas of gomobile callback interfaces
# (critical under R8 full mode so Go JNI callbacks find exact method signatures)
-keep class * implements com.arkepass.arkepassmobile.BulkTransport { *; }
-keep class * implements com.arkepass.arkepassmobile.FELTransport { *; }
-keep class * implements com.arkepass.arkepassmobile.URLOpener { *; }
-keep class * implements com.arkepass.arkepassmobile.APKInstaller { *; }

# Preserve all JNI native method declarations and their descriptors
-keepclasseswithmembernames,includedescriptorclasses class * {
    native <methods>;
}

# Preserve host bridge classes & inner/synthetic callback holders
-keep class com.arkepass.companion.UsbEpmManager { *; }
-keep class com.arkepass.companion.UsbFelManager { *; }
-keep class com.arkepass.companion.GoBackendBridge { *; }
-keep class com.arkepass.companion.GoBackendBridge$* { *; }

# Keep metadata needed by JNI/reflection and readable crash traces
-keepattributes Signature,InnerClasses,EnclosingMethod,Exceptions,SourceFile,LineNumberTable
-dontwarn go.**
-dontwarn com.arkepass.arkepassmobile.**
