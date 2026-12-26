# Keep JNI entry points (called from the native side through JNI)
-keepclasseswithmembernames class com.apikun.sheepshaver.NativeBridge { *; }

# SheepShaver native library symbols
-keepclasseswithmembernames class * { native <methods>; }
