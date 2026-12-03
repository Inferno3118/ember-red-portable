# Keep Activity zero-argument constructors for Android AppComponentFactory reflection
-keep public class * extends android.app.Activity {
    public <init>();
}

# Keep NativeActivity entry point and its JNI-invoked callbacks
-keep public class project.red.portable.app.FireRedPortableActivity {
    public <init>();
    public void triggerHaptic();
    public void showLicensesDialog();
    public void openRomPicker();
    public void openMusicFolderPicker();
    public void clearMusicFolder();
    public void openSaveExportPicker();
    public void openSaveImportPicker();
}

# Keep native method names and classes that declare native methods
-keepclasseswithmembernames,includedescriptorclasses class * {
    native <methods>;
}

# Obfuscate and strip debug source filenames
-renamesourcefileattribute SourceFile
-keepattributes SourceFile,LineNumberTable
-repackageclasses 'o'
-allowaccessmodification
