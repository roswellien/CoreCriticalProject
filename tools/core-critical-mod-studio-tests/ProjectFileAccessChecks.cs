using System;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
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

        // Test 5: deterministic regression - move/substitute checked destination during expectedContentMatcher
        var raceFile = Path.Combine(root, "replace-race.txt");
        var movedAside = Path.Combine(root, "replace-race-moved.txt");
        var initialRaceBytes = new byte[] { 10, 20, 30, 40 };
        var competitorRaceBytes = new byte[] { 91, 92, 93 };
        var updatedRaceBytes = new byte[] { 50, 60 };
        writeAtomicallyMethod.Invoke(null, new object?[] { raceFile, initialRaceBytes, null, false, null });
        bool raceMatcherInvoked = false;
        bool renameDenied = false;
        bool competitorCreated = false;
        Func<byte[], bool> raceMatcher = observed =>
        {
            raceMatcherInvoked = true;
            if (!observed.SequenceEqual(initialRaceBytes))
                throw new Exception("Test 5 failed: unexpected observed bytes");
            try
            {
                File.Move(raceFile, movedAside);
                File.WriteAllBytes(raceFile, competitorRaceBytes);
                competitorCreated = true;
            }
            catch (IOException)
            {
                renameDenied = true;
            }
            return true;
        };
        bool raceSaveSucceeded;
        try
        {
            writeAtomicallyMethod.Invoke(null, new object?[] { raceFile, updatedRaceBytes, raceMatcher, true, null });
            raceSaveSucceeded = true;
        }
        catch (TargetInvocationException ex) when (ex.InnerException is IOException)
        {
            raceSaveSucceeded = false;
        }
        if (!raceMatcherInvoked) throw new Exception("Test 5 failed: matcher not invoked");
        if (Directory.GetFiles(root, "*.tmp").Length > 0) throw new Exception("Test 5 failed: temp files leaked");
        if (renameDenied)
        {
            if (!raceSaveSucceeded) throw new Exception("Test 5 failed: save should succeed when rename is denied");
            if (File.Exists(movedAside)) throw new Exception("Test 5 failed: destination should not have moved");
            if (!File.ReadAllBytes(raceFile).SequenceEqual(updatedRaceBytes))
                throw new Exception("Test 5 failed: original did not update atomically");
        }
        else if (competitorCreated)
        {
            if (raceSaveSucceeded) throw new Exception("Test 5 failed: save overwrote competitor");
            if (!File.ReadAllBytes(raceFile).SequenceEqual(competitorRaceBytes))
                throw new Exception("Test 5 failed: competitor bytes lost");
        }
        else
        {
            throw new Exception("Test 5 failed: neither rename denial nor competitor creation occurred");
        }

        // Test 6: matcher exception rolls back transaction, leaves target intact, releases locks, and cleans temp files
        try
        {
            writeAtomicallyMethod.Invoke(
                null,
                new object?[] { raceFile, new byte[] { 70, 71, 72 }, (Func<byte[], bool>)(_ => throw new InvalidOperationException("matcher boom")), true, null });
            throw new Exception("Test 6 failed: expected matcher exception");
        }
        catch (TargetInvocationException ex) when (ex.InnerException is InvalidOperationException)
        {
            if (!File.ReadAllBytes(raceFile).SequenceEqual(updatedRaceBytes))
                throw new Exception("Test 6 failed: target modified after rollback");
            if (Directory.GetFiles(root, "*.tmp").Length > 0)
                throw new Exception("Test 6 failed: temp files leaked");
        }
        // Subsequent save succeeds, confirming rollback released transactional locks
        var postRollbackBytes = new byte[] { 80, 81 };
        writeAtomicallyMethod.Invoke(
            null,
            new object?[] { raceFile, postRollbackBytes, (Func<byte[], bool>)(b => b.SequenceEqual(updatedRaceBytes)), true, null });
        if (!File.ReadAllBytes(raceFile).SequenceEqual(postRollbackBytes))
            throw new Exception("Test 6 failed: post-rollback save did not commit");

        // Test 7: AfterTempWriteBeforePublish hook still fires on existing-file save before protected comparison
        var existingHookFile = Path.Combine(root, "existing-hook.txt");
        writeAtomicallyMethod.Invoke(null, new object?[] { existingHookFile, new byte[] { 1, 2, 3, 4 }, null, false, null });
        var existingHooks = Activator.CreateInstance(fileAccessHooksType)!;
        bool existingHookInvoked = false;
        afterTempWriteBeforePublishProperty.SetValue(existingHooks, (Action<string, string>)((targetPath, tempPath) =>
        {
            existingHookInvoked = true;
            if (!File.Exists(tempPath)) throw new Exception("Test 7 failed: temp file missing in hook");
            File.WriteAllBytes(targetPath, new byte[] { 9, 9, 9, 9 });
        }));
        try
        {
            writeAtomicallyMethod.Invoke(
                null,
                new object?[] { existingHookFile, new byte[] { 5, 5, 5, 5 }, (Func<byte[], bool>)(b => b.SequenceEqual(new byte[] { 1, 2, 3, 4 })), true, existingHooks });
            throw new Exception("Test 7 failed: expected conflict IOException");
        }
        catch (TargetInvocationException ex) when (ex.InnerException is IOException)
        {
            if (!File.ReadAllBytes(existingHookFile).SequenceEqual(new byte[] { 9, 9, 9, 9 }))
                throw new Exception("Test 7 failed: concurrent edit was not preserved");
            if (Directory.GetFiles(root, "*.tmp").Length > 0)
                throw new Exception("Test 7 failed: temp files leaked");
        }
        if (!existingHookInvoked) throw new Exception("Test 7 failed: hook not invoked");

        // Test 8: missing target on expectExisting fails visibly with no temp files
        var missingFile = Path.Combine(root, "missing-existing.txt");
        try
        {
            writeAtomicallyMethod.Invoke(null, new object?[] { missingFile, new byte[] { 1 }, null, true, null });
            throw new Exception("Test 8 failed: expected IOException for missing target");
        }
        catch (TargetInvocationException ex) when (ex.InnerException is IOException)
        {
            if (File.Exists(missingFile)) throw new Exception("Test 8 failed: missing target was created");
            if (Directory.GetFiles(root, "*.tmp").Length > 0) throw new Exception("Test 8 failed: temp files leaked");
        }

        // Test 9: hard-linked existing target is rejected before reading bytes
        var hardlinkSource = Path.Combine(root, "hardlink-source.txt");
        var hardlinkTarget = Path.Combine(root, "hardlink-target.txt");
        var hardlinkBytes = new byte[] { 31, 32, 33 };
        writeAtomicallyMethod.Invoke(null, new object?[] { hardlinkSource, hardlinkBytes, null, false, null });
        if (CreateHardLinkW(hardlinkTarget, hardlinkSource, IntPtr.Zero))
        {
            bool hardlinkMatcherCalled = false;
            try
            {
                writeAtomicallyMethod.Invoke(
                    null,
                    new object?[] { hardlinkTarget, new byte[] { 41, 42, 43 }, (Func<byte[], bool>)(_ => { hardlinkMatcherCalled = true; return true; }), true, null });
                throw new Exception("Test 9 failed: expected hardlink rejection");
            }
            catch (TargetInvocationException ex) when (ex.InnerException is IOException)
            {
                if (hardlinkMatcherCalled) throw new Exception("Test 9 failed: read external/hardlinked bytes before rejecting");
                if (!File.ReadAllBytes(hardlinkSource).SequenceEqual(hardlinkBytes))
                    throw new Exception("Test 9 failed: hardlink source modified");
                if (Directory.GetFiles(root, "*.tmp").Length > 0)
                    throw new Exception("Test 9 failed: temp files leaked");
            }
        }

        // Move directory only at very end
        Directory.Move(root, root + "-moved");
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CreateHardLinkW(string lpFileName, string lpExistingFileName, IntPtr lpSecurityAttributes);
}
