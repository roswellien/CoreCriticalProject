using System;
using System.IO;
using System.Reflection;
using CoreCriticalModStudio.Core;

internal static class ProjectFileAccessChecks
{
    public static void Run(string root)
    {
        var type = typeof(MechProject).Assembly.GetType("CoreCriticalModStudio.Core.ProjectFileAccess", true)!;
        var readAllBytesUnlinkedMethod = type.GetMethod("ReadAllBytesUnlinked", BindingFlags.Public | BindingFlags.Static)!;
        var writeAtomicallyMethod = type.GetMethod("WriteAtomically", BindingFlags.Public | BindingFlags.Static)!;
        var fileAccessHooksType = type.GetNestedType("FileAccessHooks", BindingFlags.NonPublic)!;
        var afterTempWriteBeforePublishProperty = fileAccessHooksType.GetProperty("AfterTempWriteBeforePublish", BindingFlags.Public | BindingFlags.Instance)!;

        // Test 1: absent target create then byte exact read
        var testFile = Path.Combine(root, "test.txt");
        writeAtomicallyMethod.Invoke(null, new object?[] { testFile, new byte[] { 1, 2, 3 }, null, false, null });
        var bytes1 = (byte[])readAllBytesUnlinkedMethod.Invoke(null, new object?[] { testFile, "test.txt", null })!;
        if (!bytes1.SequenceEqual(new byte[] { 1, 2, 3 })) throw new Exception("Test 1 failed: byte mismatch");

        // Test 2: expected mismatch returns IOException preserving original and no temp files
        try
        {
            writeAtomicallyMethod.Invoke(null, new object?[] { testFile, new byte[] { 4, 5, 6 }, (Func<byte[], bool>)(_ => false), true, null });
            throw new Exception("Expected a conflicting edit to fail.");
        }
        catch (TargetInvocationException ex) when (ex.InnerException is IOException)
        {
            if (!File.ReadAllBytes(testFile).SequenceEqual(new byte[] { 1, 2, 3 })) throw new Exception("Test 2 failed: original file deleted");
            if (Directory.GetFiles(root, "*.tmp").Length > 0) throw new Exception("Test 2 failed: temp files created");
        }

        // Test 3: success replace with matching original then directory can rename after handles released
        try
        {
            writeAtomicallyMethod.Invoke(null, new object?[] { testFile, new byte[] { 7, 8, 9 }, (Func<byte[], bool>)(b => b.SequenceEqual(new byte[] { 1, 2, 3 })), true, null });
        }
        catch (TargetInvocationException ex) when (ex.InnerException is IOException)
        {
            throw new Exception("Test 3 failed: unexpected IOException");
        }
        if (!File.ReadAllBytes(testFile).SequenceEqual(new byte[] { 7, 8, 9 })) throw new Exception("Test 3 failed: original file deleted");
        if (Directory.GetFiles(root, "*.tmp").Length > 0) throw new Exception("Test 3 failed: temp files created");

        // Test 4: deterministic race using Activator.CreateInstance
        var hooks = Activator.CreateInstance(fileAccessHooksType)!;
        testFile = Path.Combine(root, "competing.txt");
        bool invoked = false;
        afterTempWriteBeforePublishProperty.SetValue(hooks, (Action<string, string>)((targetPath, tempPath) =>
        {
            invoked = true;
            File.WriteAllBytes(targetPath, new byte[] { 16, 17, 18 });
        }));
        try
        {
            writeAtomicallyMethod.Invoke(null, new object?[] { testFile, new byte[] { 19, 20, 21 }, null, false, hooks });
            throw new Exception("A concurrent creation was overwritten.");
        }
        catch (TargetInvocationException ex) when (ex.InnerException is IOException)
        {
            if (!File.Exists(testFile)) throw new Exception("Test 4 failed: original file deleted");
            if (Directory.GetFiles(root, "*.tmp").Length > 0) throw new Exception("Test 4 failed: temp files created");
            var competitorBytes = File.ReadAllBytes(testFile);
            if (!competitorBytes.SequenceEqual(new byte[] { 16, 17, 18 })) throw new Exception("Test 4 failed: competitor bytes mismatch");
        }
        if (!invoked) throw new Exception("Test 4 failed: callback not invoked");

        // Move directory only at very end
        Directory.Move(root, root + "-moved");
    }
}
