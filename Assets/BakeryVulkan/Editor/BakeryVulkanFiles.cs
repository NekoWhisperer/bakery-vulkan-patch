using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using UnityEditor;
using UnityEngine;

// Puts BakeryVulkan's files or the original ones into Bakery's folder.
// Only the contents of the DLLs change. Their .meta files stay as they are, and so do their GUIDs.
[InitializeOnLoad]
public static class BakeryVulkanFiles {
    public enum Kind { Missing, Ours, Original, Damaged }

    public struct State {
        public Kind kind;
        public string version;
    }

    // The version of these scripts. tools/make_package.py puts it here.
    const string kToolVersion = "@VERSION@";

    public static readonly string[] kNames = {"optix.6.0.0.dll", "optix.1.dll", "OIDN2.dll", "cudart64_91.dll", kDriver};
    // The package has them under these names, so that importing it never overwrites a file of Bakery.
    static readonly string[] kPackaged = {"optix.bytes", "optix.bytes", "oidn2.bytes", "oidn2.bytes", "oidn2.bytes"};
    // Bakery 1.98 and newer take this one from Nvidia's driver. Bakery has no original of it, and ours would hide the one
    // of the driver, so with the original files there must be none.
    const string kDriver = "nvcuda.dll";
    const string kDriverMeta = "fileFormatVersion: 2\nguid: 8ca3d054f4a6b9d60a5d56176a151d18\nPluginImporter:\n  serializedVersion: 2\n  iconMap: {}\n  executionOrder: {}\n  isPreloaded: 0\n  isOverridable: 0\n  platformData:\n    data:\n      first:\n        Any: \n      second:\n        enabled: 0\n        settings: {}\n    data:\n      first:\n        Editor: Editor\n      second:\n        enabled: 0\n        settings:\n          DefaultValueInitialized: true\n  userData: \n  assetBundleName: \n  assetBundleVariant: \n";
    // Open Image Denoise for newer and older AMD drivers. OIDN2.dll loads it from these folders in the folder of the package.
    static readonly string[] kFolders = {"oidn-2.5.1", "oidn-2.4.1"};
    static readonly Dictionary<string, State> known = new Dictionary<string, State>();
    static bool waiting;
    static DateTime notBefore;

    static BakeryVulkanFiles() {
        CheckSoon();
    }

    public static string BakeryFolder {
        get { return Path.Combine(Application.dataPath, "Editor/x64/Bakery"); }
    }

    static string PackageFolder {
        get { return Path.Combine(Application.dataPath, "BakeryVulkan/Files"); }
    }

    // Unity ignores folders whose name ends with "~", so these copies are never loaded or built into anything.
    public static string OriginalsFolder {
        get { return Path.Combine(Application.dataPath, "BakeryVulkan/Originals~"); }
    }

    static string ChoiceFile {
        get { return Path.Combine(OriginalsFolder, "choice.txt"); }
    }

    // "vulkan", "nvidia", "keep <version>, not <version>" (the user does not want to replace the first with the second), or empty
    static string Choice {
        get { return File.Exists(ChoiceFile) ? File.ReadAllText(ChoiceFile).Trim() : ""; }
        set {
            Directory.CreateDirectory(OriginalsFolder);
            File.WriteAllText(ChoiceFile, value);
        }
    }

    // Reads the file itself. Unity's FileVersionInfo does not see the version information of every DLL, and an original
    // file that is not recognised would be lost. So every DLL that is not from BakeryVulkan counts as an original one.
    public static State Look(string path) {
        State s = new State();
        s.version = "";
        FileInfo file = new FileInfo(path);
        if (!file.Exists) {
            s.kind = Kind.Missing;
            return s;
        }
        string key = path + "|" + file.Length + "|" + file.LastWriteTimeUtc.Ticks;
        if (known.ContainsKey(key)) {
            return known[key];
        }
        byte[] b = File.ReadAllBytes(path);
        bool dll = b.Length > 4096 && b[0] == 'M' && b[1] == 'Z';
        if (Find(b, Encoding.ASCII.GetBytes("BakeryVulkan")) < 0 && Find(b, Encoding.Unicode.GetBytes("BakeryVulkan")) < 0) {
            s.kind = dll ? Kind.Original : Kind.Damaged;
        } else {
            s.kind = dll ? Kind.Ours : Kind.Damaged;
            byte[] name = Encoding.Unicode.GetBytes("ProductVersion");
            int at = Find(b, name);
            for (at = at < 0 ? b.Length : at + name.Length; at + 1 < b.Length && b[at] == 0 && b[at + 1] == 0;) {
                at += 2;
            }
            for (; at + 1 < b.Length && (b[at] != 0 || b[at + 1] != 0) && s.version.Length < 64; at += 2) {
                s.version += BitConverter.ToChar(b, at);
            }
            if (s.version == "") {
                s.version = "0.1.0";
            }
        }
        known[key] = s;
        return s;
    }

    static int Find(byte[] b, byte[] text) {
        for (int i = Array.IndexOf(b, text[0]); i >= 0 && i + text.Length <= b.Length; i = Array.IndexOf(b, text[0], i + 1)) {
            int n = 1;
            while (n < text.Length && b[i + n] == text[n]) {
                n++;
            }
            if (n == text.Length) {
                return i;
            }
        }
        return -1;
    }

    public static State[] Installed() {
        State[] s = new State[kNames.Length];
        for (int i = 0; i < s.Length; i++) {
            s[i] = Look(Path.Combine(BakeryFolder, kNames[i]));
            if (kNames[i] == kDriver && s[i].kind == Kind.Missing) {
                s[i].kind = Kind.Original;
            }
        }
        return s;
    }

    public static bool All(State[] states, Kind kind) {
        return Array.TrueForAll(states, delegate(State s) { return s.kind == kind; });
    }

    static bool Any(State[] states, Kind kind) {
        return Array.Exists(states, delegate(State s) { return s.kind == kind; });
    }

    public static List<string> MissingOriginals() {
        List<string> list = new List<string>();
        foreach (string name in kNames) {
            if (name != kDriver && Look(Path.Combine(OriginalsFolder, name)).kind != Kind.Original) {
                list.Add(name);
            }
        }
        return list;
    }

    // ---- the check after Unity has started, and after an import
    public static void CheckSoon() {
        known.Clear();      // A new file can have the size and the date of the old one.
        if (!waiting && !UnityEditorInternal.InternalEditorUtility.inBatchMode) {
            waiting = true;
            EditorApplication.update += WhenIdle;
        }
    }

    static void WhenIdle() {
        if (EditorApplication.isCompiling || EditorApplication.isUpdating || EditorApplication.isPlayingOrWillChangePlaymode || BakeryVulkanWindow.Baking() || DateTime.UtcNow < notBefore) {
            return;
        }
        EditorApplication.update -= WhenIdle;
        waiting = false;
        known.Clear();
        string outdated = Outdated();
        if (outdated != null) {
            if (!Recompile()) {
                UnityEngine.Debug.LogWarning("BakeryVulkan: " + outdated);
            }
            return;
        }
        if (!Directory.Exists(BakeryFolder)) {
            return;
        }
        try {
            List<string> broken = Choice == "nvidia" ? new List<string>() : Broken(false);
            Alert(broken);
            if (broken.Count > 0) {
                return;
            }
            Check();
            BringBackFolders();
            RemoveOld();
        } catch (Exception e) {
            UnityEngine.Debug.LogError("BakeryVulkan could not check Bakery's files: " + e.Message);
        } finally {
            BakeryVulkanWindow.ReloadOpen();
        }
    }

    // Sometimes Unity goes on with the old scripts after a package was imported. Asks once for each package, because it
    // cannot help if another script has an error. Then the next check shows the warning.
    static bool Recompile() {
        const string key = "BakeryVulkan.recompiled";
        string wanted = kToolVersion + " " + PackageVersion();
        if (SessionState.GetString(key, "") == wanted) {
            return false;
        }
        SessionState.SetString(key, wanted);
        foreach (string name in new string[] {"BakeryVulkanFiles.cs", "BakeryVulkanWindow.cs"}) {
            // All packages up to 1.0.0-dev.40 have the same date, and Unity takes a file with the date of the old one for unchanged.
            try {
                File.SetLastWriteTimeUtc(Path.Combine(Application.dataPath, "BakeryVulkan/Editor/" + name), DateTime.UtcNow);
            } catch (Exception) {
                // then Unity may go on with the old scripts, and the next check shows the warning
            }
            AssetDatabase.ImportAsset("Assets/BakeryVulkan/Editor/" + name, ImportAssetOptions.ForceUpdate);
        }
#if UNITY_2019_3_OR_NEWER
        UnityEditor.Compilation.CompilationPipeline.RequestScriptCompilation();
#endif
        notBefore = DateTime.UtcNow.AddSeconds(5);      // Unity does not start at once
        CheckSoon();
        return true;
    }

    // ---- missing and damaged files
    // One message for all files. It comes once after each start of Unity, and again only if other files are affected.
    static void Alert(List<string> broken) {
        const string key = "BakeryVulkan.broken";
        string text = broken.Count > 0 ? BrokenText(broken) : "";
        if (SessionState.GetString(key, "") == text) {
            return;
        }
        SessionState.SetString(key, text);
        if (text != "") {
            UnityEngine.Debug.LogError("BakeryVulkan: " + text);
            EditorUtility.DisplayDialog("BakeryVulkan", text, "OK");
        }
    }

    public static string BrokenText(List<string> broken) {
        return "These files are missing or damaged:\n" + string.Join("\n", broken.ToArray())
            + "\n\nImport the BakeryVulkan package again and keep every item ticked. If the files disappear again, an antivirus program may have removed them.";
    }

    // The files of the package that are missing or damaged. files.txt has the size and the SHA-256 of each one. Reading all
    // of them takes a moment, so a file is only read again if its size or date has changed, or if everything is asked for.
    public static List<string> Broken(bool readAll) {
        List<string> broken = new List<string>();
        string list = Path.Combine(PackageFolder, "files.txt");
        if (!File.Exists(list)) {
            broken.Add(AssetPath(list) + " (missing)");
            return broken;
        }
        string seenFile = Path.Combine(Path.GetDirectoryName(Application.dataPath), "Library/BakeryVulkan-checked.txt");
        List<string> seen = new List<string>(), before = new List<string>(!readAll && File.Exists(seenFile) ? File.ReadAllLines(seenFile) : new string[0]);
        foreach (string line in File.ReadAllLines(list)) {
            // <SHA-256> <size> <path in Files>
            string[] part = line.Split(new char[] {' '}, 3);
            if (part.Length != 3 || part[0].Length != 64) {
                continue;
            }
            FileInfo file = new FileInfo(Path.Combine(PackageFolder, part[2]));
            if (!file.Exists && part[2].StartsWith("oidn-") && Directory.Exists(Path.Combine(BakeryFolder, Path.GetDirectoryName(part[2])))) {
                file = new FileInfo(Path.Combine(BakeryFolder, part[2]));
            }
            if (!file.Exists) {
                broken.Add(AssetPath(file.FullName) + " (missing)");
                continue;
            }
            string mark = line + " " + file.LastWriteTimeUtc.Ticks;
            if (file.Length.ToString() == part[1] && (before.Contains(mark) || Checksum(file.FullName) == part[0])) {
                seen.Add(mark);
            } else {
                broken.Add(AssetPath(file.FullName) + " (damaged)");
            }
        }
        try {
            Directory.CreateDirectory(Path.GetDirectoryName(seenFile));
            File.WriteAllLines(seenFile, seen.ToArray());
        } catch (Exception) {
            // then the files are read again next time
        }
        return broken;
    }

    static string AssetPath(string path) {
        path = Path.GetFullPath(path).Replace('\\', '/');
        string project = Path.GetFullPath(Path.GetDirectoryName(Application.dataPath)).Replace('\\', '/') + "/";
        return path.StartsWith(project) ? path.Substring(project.Length) : path;
    }

    // Importing a package adds and replaces files, but never deletes one. So files that only older versions had are
    // removed here. The list has each one with the checksum of every released copy, and a file that differs stays.
    static void RemoveOld() {
        string list = Path.Combine(PackageFolder, "old_files.txt");
        if (!File.Exists(list)) {
            return;
        }
        for (int i = 0; i < kNames.Length; i++) {
            // An older version that the user kept may still need its files.
            string path = Path.Combine(BakeryFolder, kNames[i]);
            if (Look(path).kind == Kind.Ours && !Same(path, Path.Combine(PackageFolder, kPackaged[i]))) {
                return;
            }
        }
        List<string> removed = new List<string>();
        foreach (string line in File.ReadAllLines(list)) {
            // <SHA-256> <path in the project>
            string asset = line.Length > 65 ? line.Substring(65) : "";
            bool own = asset.StartsWith("Assets/BakeryVulkan/") || asset.StartsWith("Assets/Editor/x64/Bakery/oidn-");
            if (!own || asset.Contains("..") || Array.IndexOf(kNames, Path.GetFileName(asset)) >= 0) {
                continue;
            }
            string path = Path.Combine(Path.GetDirectoryName(Application.dataPath), asset);
            if (!File.Exists(path) || Checksum(path) != line.Substring(0, 64)) {
                continue;
            }
            // also deletes the .meta file
            if (!AssetDatabase.DeleteAsset(asset)) {
                UnityEngine.Debug.LogWarning("BakeryVulkan: " + asset + " is left over from an older version and could not be deleted.");
                continue;
            }
            removed.Add(asset);
            string folder = Path.GetDirectoryName(path);
            if (Directory.Exists(folder) && Directory.GetFileSystemEntries(folder).Length == 0) {
                AssetDatabase.DeleteAsset(asset.Substring(0, asset.LastIndexOf('/')));
            }
        }
        if (removed.Count > 0) {
            UnityEngine.Debug.Log("BakeryVulkan: removed files that only older versions used:\n" + string.Join("\n", removed.ToArray()));
        }
    }

    static string Checksum(string path) {
        using (System.Security.Cryptography.SHA256 sha = System.Security.Cryptography.SHA256.Create())
        using (FileStream f = File.OpenRead(path)) {
            return BitConverter.ToString(sha.ComputeHash(f)).Replace("-", "").ToLowerInvariant();
        }
    }

    public static void Check() {
        if (!Directory.Exists(BakeryFolder)) {
            return;
        }
        SaveOriginals();
        State[] now = Installed();
        string choice = Choice;
        bool bakerysOwn = Array.Exists(kNames, delegate(string n) { return n != kDriver && Look(Path.Combine(BakeryFolder, n)).kind == Kind.Original; });
        if (!bakerysOwn && choice == "nvidia") {
            choice = "vulkan";      // the files were replaced in another way since
        }
        if (bakerysOwn && choice != "nvidia") {
            string text = choice == "" ? "Bakery uses its original files now. They only work with an Nvidia card.\n\nUse BakeryVulkan instead? It works with AMD, Intel and Nvidia cards that have hardware ray tracing."
                                       : "Bakery's original files are back, probably from an update or an import. They only work with an Nvidia card.\n\nSwitch to BakeryVulkan again?";
            if (EditorUtility.DisplayDialog("BakeryVulkan", text + "\n\nThe original files are saved, and you can switch in Bakery's menu under \"Vulkan settings\".", "Use BakeryVulkan", "Keep the original files")) {
                Report(Use(true));
            } else {
                Choice = "nvidia";
                RemoveDriver(now);
            }
            return;
        }
        if (choice == "nvidia" || (choice != "vulkan" && !Any(now, Kind.Ours))) {
            RemoveDriver(now);
            return;
        }
        string old = null, next = PackageVersion();
        List<string> repair = new List<string>();
        for (int i = 0; i < now.Length; i++) {
            string path = Path.Combine(BakeryFolder, kNames[i]);
            if (Same(Path.Combine(PackageFolder, kPackaged[i]), path)) {
                continue;
            }
            if (now[i].kind == Kind.Ours && now[i].version != next) {
                old = now[i].version;
            } else {
                repair.Add(kNames[i]);
            }
        }
        if (old == null && repair.Count > 0) {
            // The package still has them. The tool of version 0.8.0 also leaves one out if it is still loaded during the import.
            string error = Use(true);
            if (error == null) {
                UnityEngine.Debug.Log("BakeryVulkan: put missing or damaged files in Bakery's folder in place again: " + string.Join(", ", repair.ToArray()));
            } else {
                Report(error);
            }
            return;
        }
        string keep = "keep " + old + ", not " + next;
        if (old == null || choice == keep) {
            return;
        }
        string question = "Bakery's folder has files of BakeryVulkan version " + old + ". This package brings version " + next, yes = "Use version " + next;
        if (Compare(next, old) < 0) {
            yes = "Roll back to " + next;
            question += ", which is older.\n\nRoll back to version " + next + "?\n\nIf you keep version " + old + ", import its package again, because the scripts of this tool are already the older ones.";
        } else {
            question += ".\n\nReplace them?";
        }
        if (EditorUtility.DisplayDialog("BakeryVulkan", question, yes, "Keep version " + old)) {
            Report(Use(true));
        } else {
            Choice = keep;
        }
    }

    // Less than 0 if a is older than b, 0 if they are the same, more than 0 if a is newer. Null if nobody can tell.
    // The order is 1.0.0, 1.1.0-beta.1, 1.1.0-beta.2, 1.1.0 (see https://semver.org). In 1.1.0-dev.52+ef64d73 the number
    // counts the commits, and the part after the "+" does not count for the order.
    public static int? Compare(string a, string b) {
        int[] x = Numbers(a), y = Numbers(b);
        if (x == null || y == null) {
            return null;
        }
        for (int i = 0; i < 3; i++) {
            if (x[i] != y[i]) {
                return x[i].CompareTo(y[i]);
            }
        }
        string p = AfterHyphen(a), q = AfterHyphen(b);
        if (a == b) {
            return 0;
        }
        // Without a number, nobody knows when a test build was made. Neither does its number tell if a beta is newer.
        bool betas = p != "" && q != "", dev = p.StartsWith("dev"), dev2 = q.StartsWith("dev");
        if (p == q || (dev && !p.StartsWith("dev.")) || (dev2 && !q.StartsWith("dev.")) || (betas && dev != dev2)) {
            return null;
        }
        if (p == "" || q == "") {
            return p == "" ? 1 : -1;
        }
        string[] s = p.Split('.'), t = q.Split('.');
        for (int i = 0; i < s.Length && i < t.Length; i++) {
            int m, n;
            bool first = int.TryParse(s[i], out m), second = int.TryParse(t[i], out n);
            int c = first && second ? m.CompareTo(n) : first != second ? (first ? -1 : 1) : string.CompareOrdinal(s[i], t[i]);
            if (c != 0) {
                return c;
            }
        }
        return s.Length.CompareTo(t.Length);
    }

    static string AfterHyphen(string version) {
        version = version.Split('+')[0];
        int at = version.IndexOf('-');
        return at < 0 ? "" : version.Substring(at + 1);
    }

    static int[] Numbers(string version) {
        string[] parts = version.Split('-', '+')[0].Split('.');
        int[] n = new int[3];
        for (int i = 0; i < parts.Length; i++) {
            if (i > 2 || !int.TryParse(parts[i], out n[i])) {
                return null;
            }
        }
        // The packages of versions 0.1.0 to 0.10.0 call themselves 2.0 to 11.0.
        return parts.Length == 2 ? new int[] {0, n[0] - 1, 0} : parts.Length == 3 ? n : null;
    }

    // Bakery's own package can bring back the four original files, but it leaves our fifth one there.
    static void RemoveDriver(State[] now) {
        bool alone = now[now.Length - 1].kind == Kind.Ours;
        for (int i = 0; i + 1 < now.Length; i++) {
            alone = alone && now[i].kind == Kind.Original;
        }
        if (alone) {
            Report(Use(false));
        }
    }

    // Unity keeps running the old scripts after an import if any script in the project has an error. They may not know all
    // files of the new package. Returns null if the scripts and the package belong together.
    public static string Outdated() {
        string package = PackageVersion();
        if (package == "" || package == kToolVersion) {
            return null;
        }
        return "Unity still runs the scripts of version " + kToolVersion + ", but the package is version " + package + ". If this stays after a restart of Unity, fix the red errors in the Console first. Then delete the folder Assets/BakeryVulkan/Editor and import the BakeryVulkan package again.";
    }

    // Whether the other files are the ones of this package, and only this one is not there
    public static bool DriverMissing() {
        for (int i = 0; i < kNames.Length; i++) {
            string path = Path.Combine(BakeryFolder, kNames[i]);
            if (kNames[i] == kDriver ? File.Exists(path) : !Same(path, Path.Combine(PackageFolder, kPackaged[i]))) {
                return false;
            }
        }
        return true;
    }

    static void Report(string error) {
        if (error == null) {
            UnityEngine.Debug.Log("BakeryVulkan: the files in Bakery's folder were replaced.");
        } else {
            EditorUtility.DisplayDialog("BakeryVulkan", error, "OK");
        }
    }

    public static string PackageVersion() {
        return Look(Path.Combine(PackageFolder, kPackaged[0])).version;
    }

    static void SaveOriginals() {
        foreach (string name in kNames) {
            string from = Path.Combine(BakeryFolder, name), to = Path.Combine(OriginalsFolder, name);
            if (name != kDriver && Look(from).kind == Kind.Original && !Same(from, to)) {
                Directory.CreateDirectory(OriginalsFolder);
                Copy(from, to);
            }
        }
    }

    // ---- replacing the files
    // Returns null, or what went wrong. All files change, or none.
    public static string Use(bool vulkan) {
        if (BakeryVulkanWindow.Baking()) {
            return "Bakery is baking. Try again when it is done.";
        }
        if (vulkan && Outdated() != null) {
            return Outdated();
        }
        List<string> broken = vulkan ? Broken(false) : new List<string>();
        if (broken.Count > 0) {
            return BrokenText(broken);
        }
        List<int> changed = new List<int>();
        string undo = Path.Combine(OriginalsFolder, "undo");
        try {
            SaveOriginals();
            string[] from = new string[kNames.Length];
            for (int i = 0; i < kNames.Length; i++) {
                if (!vulkan && kNames[i] == kDriver) {
                    continue;       // is deleted
                }
                from[i] = vulkan ? Path.Combine(PackageFolder, kPackaged[i]) : Path.Combine(OriginalsFolder, kNames[i]);
                if (Look(from[i]).kind != (vulkan ? Kind.Ours : Kind.Original)) {
                    return vulkan ? "The file " + from[i] + " is missing or damaged. Import the BakeryVulkan package again."
                                  : "There is no saved copy of the original " + kNames[i] + ". Import that file from Bakery's own package first.";
                }
            }
            Directory.CreateDirectory(undo);
            for (int i = 0; i < kNames.Length; i++) {
                string to = Path.Combine(BakeryFolder, kNames[i]), old = Path.Combine(undo, kNames[i]);
                if (from[i] == null ? Look(to).kind != Kind.Ours : Same(from[i], to)) {
                    continue;
                }
                if (File.Exists(old)) {
                    File.Delete(old);
                }
                if (File.Exists(to)) {
                    Copy(to, old);
                }
                changed.Add(i);
                if (from[i] == null) {
                    File.SetAttributes(to, FileAttributes.Normal);
                    File.Delete(to);
                    File.Delete(to + ".meta");
                    continue;
                }
                Copy(from[i], to);
                if (kNames[i] == kDriver && !File.Exists(to + ".meta")) {
                    File.WriteAllText(to + ".meta", kDriverMeta);
                }
            }
            Choice = vulkan ? "vulkan" : "nvidia";
        } catch (Exception e) {
            string text = "The files could not be replaced: " + e.Message;
            foreach (int i in changed) {
                string to = Path.Combine(BakeryFolder, kNames[i]), old = Path.Combine(undo, kNames[i]);
                try {
                    if (File.Exists(old)) {
                        if (kNames[i] == kDriver && !File.Exists(to + ".meta")) {
                            File.WriteAllText(to + ".meta", kDriverMeta);
                        }
                        if (!Same(old, to)) {
                            Copy(old, to);
                        }
                    } else {
                        File.Delete(to);
                        if (kNames[i] == kDriver) {
                            File.Delete(to + ".meta");
                        }
                    }
                } catch (Exception e2) {
                    text += "\n" + kNames[i] + " could not be put back: " + e2.Message + "\nThe previous file is in " + undo;
                }
            }
            return text;
        }
        try {
            Directory.Delete(undo, true);
        } catch (Exception) {
            // only a copy that is not needed any more
        }
        AssetDatabase.Refresh();
        return null;
    }

    // Up to version 0.11.1 these folders were in Bakery's folder. As long as they are there, Unity also shows the files of a
    // new package there. An older OIDN2.dll that the user keeps still needs them there.
    static void BringBackFolders() {
        string dll = Path.Combine(BakeryFolder, "OIDN2.dll");
        if (Look(dll).kind == Kind.Ours && !Same(dll, Path.Combine(PackageFolder, "oidn2.bytes"))) {
            return;
        }
        bool moved = false;
        foreach (string name in kFolders) {
            string from = Path.Combine(BakeryFolder, name), to = Path.Combine(PackageFolder, name);
            if (!Directory.Exists(from)) {
                continue;
            }
            moved = true;
            // The .meta files go with them, so Unity sees the same assets in another place.
            if (!Directory.Exists(to)) {
                Directory.Move(from, to);
            } else {
                foreach (string file in Directory.GetFiles(from)) {
                    MoveFile(file, Path.Combine(to, Path.GetFileName(file)));
                }
                Directory.Delete(from);
            }
            if (File.Exists(from + ".meta")) {
                MoveFile(from + ".meta", to + ".meta");
            }
        }
        if (moved) {
            AssetDatabase.Refresh();
        }
    }

    // What the package folder already has is newer.
    static void MoveFile(string from, string to) {
        if (File.Exists(to)) {
            File.SetAttributes(from, FileAttributes.Normal);
            File.Delete(from);
        } else {
            File.Move(from, to);
        }
    }

    // Copies through a second file and compares, so that a full disk or a crash cannot leave half a DLL.
    static void Copy(string from, string to) {
        Directory.CreateDirectory(OriginalsFolder);
        string temp = Path.Combine(OriginalsFolder, "copy.tmp");
        if (File.Exists(temp)) {
            File.Delete(temp);
        }
        File.Copy(from, temp);
        File.SetAttributes(temp, FileAttributes.Normal);
        if (!Same(from, temp)) {
            throw new IOException("the copy of " + from + " is damaged");
        }
        if (File.Exists(to)) {
            File.SetAttributes(to, FileAttributes.Normal);
            File.Delete(to);
        }
        File.Move(temp, to);
    }

    static bool Same(string a, string b) {
        FileInfo x = new FileInfo(a), y = new FileInfo(b);
        if (!x.Exists || !y.Exists || x.Length != y.Length) {
            return false;
        }
        using (FileStream f = x.OpenRead(), g = y.OpenRead()) {
            byte[] p = new byte[1 << 16], q = new byte[1 << 16];
            for (;;) {
                int n = Fill(f, p), m = Fill(g, q);
                if (n != m) {
                    return false;
                }
                for (int i = 0; i < n; i++) {
                    if (p[i] != q[i]) {
                        return false;
                    }
                }
                if (n < p.Length) {
                    return true;
                }
            }
        }
    }

    static int Fill(Stream s, byte[] b) {
        int n = 0, k;
        while (n < b.Length && (k = s.Read(b, n, b.Length - n)) > 0) {
            n += k;
        }
        return n;
    }
}

class BakeryVulkanImport : AssetPostprocessor {
    static void OnPostprocessAllAssets(string[] imported, string[] deleted, string[] moved, string[] movedFrom) {
        foreach (string path in imported) {
            if (path.StartsWith("Assets/BakeryVulkan/Files/") || path.StartsWith("Assets/Editor/x64/Bakery/oidn-") || Array.IndexOf(BakeryVulkanFiles.kNames, Path.GetFileName(path)) >= 0) {
                BakeryVulkanFiles.CheckSoon();
                return;
            }
        }
    }
}
