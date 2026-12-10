#pragma once

// Product folder classification, ranking, Frontier drive probes, and sibling
// visibility tests. Included after the installer rig's scratch-file and
// assertion helpers.

static void setProductWriteTime(const std::wstring& path, WORD year, WORD month, WORD day, WORD hour) {
    SYSTEMTIME st{};
    st.wYear = year;
    st.wMonth = month;
    st.wDay = day;
    st.wHour = hour;
    FILETIME ft{};
    SystemTimeToFileTime(&st, &ft);
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        SetFileTime(h, nullptr, nullptr, &ft);
        CloseHandle(h);
    }
}

static bool writeProductFixture(const std::wstring& dir, const std::string& version,
                                const std::string& name, WORD year = 2026, WORD month = 1,
                                WORD day = 1, WORD hour = 0) {
    makeTree(dir);
    const std::wstring exe = joinPath(dir, L"EliteDangerous64.exe");
    if (!writeAll(exe, "fixture")) return false;
    setProductWriteTime(exe, year, month, day, hour);
    if (!version.empty() || !name.empty()) {
        std::string json = "{";
        bool needComma = false;
        if (!name.empty()) {
            json += "\"name\":" + jsonString(fromUtf8(name));
            needComma = true;
        }
        if (!version.empty()) {
            if (needComma) json += ",";
            json += "\"Version\":" + jsonString(fromUtf8(version));
            needComma = true;
        }
        if (needComma) json += ",";
        json += "\"executable\":\"EliteDangerous64.exe\"}";
        if (!writeAll(joinPath(dir, L"VersionInfo.txt"), json)) return false;
    }
    return true;
}

static void testProductDetectionAndRanking(const std::wstring& scratch) {
    printf("\nProduct SKU classification, sibling ranking, and duplicate visibility\n");
    const std::wstring root = joinPath(scratch, L"product-detection");
    removeTree(root);

    // 0. Executable version-string Odyssey discriminator, VersionInfo.txt parser, and version parser.
    {
        check(versionStringsNameOdysseyElite(L"Elite Dangerous: Odyssey", L"Elite Dangerous: Odyssey Executable"),
              "Odyssey version strings read as Odyssey");
        check(!versionStringsNameOdysseyElite(L"Elite:Dangerous", L"Elite:Dangerous Executable"),
              "Legacy Horizons version strings do not read as Odyssey");
        check(!versionStringsNameOdysseyElite(L"Samsung Odyssey", L"Headset Helper"),
              "unrelated binary mentioning Odyssey without Elite does not read as Odyssey");
        check(!versionStringsNameOdysseyElite(L"", L""),
              "empty version strings do not read as Odyssey");

        const std::wstring verDir = joinPath(root, L"version-parse");
        makeTree(verDir);
        const std::wstring fakeExe = joinPath(verDir, L"EliteDangerous64.exe");
        writeAll(fakeExe, "fixture");
        check(!eliteExeIsOdyssey(fakeExe) && !eliteExeIsLegacy(fakeExe),
              "non-PE fixture file is neither Odyssey nor legacy by version resource");

        ProductVersionInfo info;
        check(!readProductVersionInfo(verDir, &info), "missing VersionInfo.txt returns false");
        writeAll(joinPath(verDir, L"VersionInfo.txt"),
                 "\xEF\xBB\xBF{\"Name\":\"Elite Dangerous: Odyssey\",\"version\":\"2026.10.23.334925\","
                 "\"Executable\":\"EliteDangerous64.exe\",\"steamaware\":\"False\",\"offline\":true}");
        check(readProductVersionInfo(verDir, &info) && info.complete() &&
                  info.name == "Elite Dangerous: Odyssey" && info.version == "2026.10.23.334925" &&
                  info.executable == "EliteDangerous64.exe" && !info.steamAware && info.offline,
              "readProductVersionInfo parses BOM, mixed-case keys, string steamaware, and offline");
        writeAll(joinPath(verDir, L"VersionInfo.txt"),
                 "{\"name\":\"Elite Dangerous: Odyssey\",\"Version\":\"2026.10.23.334925\"}");
        check(readProductVersionInfo(verDir, &info) && !info.complete() &&
                  info.hasName && info.hasVersion && !info.hasExecutable,
              "partial VersionInfo.txt parses metadata while marking complete() false for direct launch");
        writeAll(joinPath(verDir, L"VersionInfo.txt"), "{not-json");
        check(!readProductVersionInfo(verDir, &info), "malformed VersionInfo.txt returns false");

        std::vector<long long> parts;
        check(parseGameVersion("2026.10.23.334925", &parts) && parts.size() == 4 &&
                  parts[0] == 2026 && parts[1] == 10 && parts[2] == 23 && parts[3] == 334925,
              "parseGameVersion parses Frontier date-based 4-part versions");
        check(parseGameVersion("4.2", &parts) && parts.size() == 2 && parts[0] == 4 && parts[1] == 2,
              "parseGameVersion parses 2-part versions");
        check(!parseGameVersion("4", &parts) && !parseGameVersion("1.2.3.4.5", &parts) &&
                  !parseGameVersion("4.2a", &parts) && !parseGameVersion("", &parts) &&
                  !parseGameVersion("1234567890.1", &parts),
              "parseGameVersion rejects 1-part, 5-part, non-digit, empty, and >9-digit versions");
    }

    // 1. Odyssey classification for Frontier SKU folders, VersionInfo.txt names,
    //    trailing separators, and host paths containing "odyssey" above a non-Odyssey leaf.
    {
        const std::wstring skuDir = joinPath(root, L"sku\\Products\\FORC-FDEV-DO-1000");
        check(writeProductFixture(skuDir, "", ""), "SKU-only fixture written");
        GameInstall gi;
        check(describeDirWithInstalls(skuDir, L"Frontier launcher", {}, &gi) &&
                  gi.odyssey && gi.product == L"FORC-FDEV-DO-1000",
              "FORC-FDEV-DO-1000 is classified as Odyssey even without VersionInfo.txt");

        GameInstall trailing;
        check(describeDirWithInstalls(skuDir + L"\\", L"Frontier launcher", {}, &trailing) &&
                  trailing.odyssey && trailing.product == L"FORC-FDEV-DO-1000",
              "a trailing backslash on a product path preserves its product leaf and Odyssey classification");

        const std::wstring live40SkuDir = joinPath(root, L"sku\\Products\\FORC-FDEV-DO-38-IN-40");
        check(writeProductFixture(live40SkuDir, "", ""), "FORC-FDEV-DO-38-IN-40 SKU fixture written");
        GameInstall live40;
        check(describeDirWithInstalls(live40SkuDir, L"Frontier launcher", {}, &live40) &&
                  live40.odyssey,
              "other FORC-FDEV-DO-* Odyssey/Live-4.0 SKU folders are classified as Odyssey");

        const std::wstring legacySkuDir = joinPath(root, L"sku\\Products\\FORC-FDEV-D-1010");
        check(writeProductFixture(legacySkuDir, "", ""), "legacy SKU fixture written");
        GameInstall legacySku;
        check(describeDirWithInstalls(legacySkuDir, L"Frontier launcher", {}, &legacySku) &&
                  !legacySku.odyssey,
              "FORC-FDEV-D-1010 is not classified as Odyssey");

        const std::wstring customDir = joinPath(root, L"custom\\Products\\live-client-64");
        check(writeProductFixture(customDir, "2026.10.23.334925", "Elite Dangerous: Odyssey"),
              "custom folder with Odyssey VersionInfo.txt written");
        GameInstall custom;
        check(describeDirWithInstalls(customDir, L"Frontier launcher", {}, &custom) &&
                  custom.odyssey && custom.version == "2026.10.23.334925",
              "VersionInfo.txt naming Odyssey classifies a non-standard product folder as Odyssey");

        // Host path containing "odyssey" in a parent folder must not mark elite-dangerous-64 as Odyssey.
        const std::wstring hostOdyssey = joinPath(root, L"odyssey-host\\Products\\elite-dangerous-64");
        check(writeProductFixture(hostOdyssey, "2022.01.19.280105", "Elite: Dangerous"),
              "non-Odyssey leaf under a path containing odyssey written");
        GameInstall nonOdyssey;
        check(describeDirWithInstalls(hostOdyssey, L"Frontier launcher", {}, &nonOdyssey) &&
                  !nonOdyssey.odyssey,
              "parent path containing odyssey does not classify a non-Odyssey leaf folder as Odyssey");
    }

    // 2. Sibling ranking under a launcher root: FORC-FDEV-DO-1000 vs elite-dangerous-odyssey-64
    //    in both directions, by VersionInfo.txt version and by EliteDangerous64.exe write time.
    {
        // Real-world regression: stale elite-dangerous-odyssey-64 alongside newer FORC-FDEV-DO-1000.
        const std::wstring launchRoot = joinPath(root, L"rank-sku-newer\\EDLaunch");
        const std::wstring namedDir = joinPath(launchRoot, L"Products\\elite-dangerous-odyssey-64");
        const std::wstring skuDir = joinPath(launchRoot, L"Products\\FORC-FDEV-DO-1000");
        check(writeProductFixture(namedDir, "2024.08.01.300000", "Elite: Dangerous", 2024, 8, 1, 10) &&
                  writeProductFixture(skuDir, "2026.10.23.334925", "Elite: Dangerous", 2026, 10, 23, 12),
              "stale named folder and newer SKU folder created");
        GameInstall picked;
        check(describeDirWithInstalls(launchRoot, L"Frontier launcher", {}, &picked) &&
                  picked.dir == canonicalPath(skuDir),
              "describeDirWithInstalls picks newer FORC-FDEV-DO-1000 over stale elite-dangerous-odyssey-64");

        // Selecting the Products folder itself also ranks its children.
        GameInstall pickedProducts;
        check(describeDirWithInstalls(joinPath(launchRoot, L"Products"), L"Frontier launcher", {}, &pickedProducts) &&
                  pickedProducts.dir == canonicalPath(skuDir),
              "describeDirWithInstalls on the Products folder itself picks the highest-ranked product");

        // Higher VersionInfo.txt version beats an older folder even if the stale exe was touched later.
        setProductWriteTime(joinPath(namedDir, L"EliteDangerous64.exe"), 2026, 12, 1, 12);
        GameInstall versionWins;
        check(describeDirWithInstalls(launchRoot, L"Frontier launcher", {}, &versionWins) &&
                  versionWins.dir == canonicalPath(skuDir),
              "higher VersionInfo.txt version beats a newer file mtime on a stale copy");

        // Reverse direction: newer elite-dangerous-odyssey-64 beats stale FORC-FDEV-DO-1000.
        const std::wstring revRoot = joinPath(root, L"rank-named-newer\\EDLaunch");
        const std::wstring revNamed = joinPath(revRoot, L"Products\\elite-dangerous-odyssey-64");
        const std::wstring revSku = joinPath(revRoot, L"Products\\FORC-FDEV-DO-1000");
        check(writeProductFixture(revNamed, "2026.10.23.334925", "Elite: Dangerous", 2026, 10, 23, 12) &&
                  writeProductFixture(revSku, "2024.08.01.300000", "Elite: Dangerous", 2024, 8, 1, 10),
              "newer named folder and stale SKU folder created");
        GameInstall pickedRev;
        check(describeDirWithInstalls(revRoot, L"Frontier launcher", {}, &pickedRev) &&
                  pickedRev.dir == canonicalPath(revNamed),
              "describeDirWithInstalls picks newer elite-dangerous-odyssey-64 over stale FORC-FDEV-DO-1000");

        // Same version (or no VersionInfo.txt): newer EliteDangerous64.exe write time wins in both directions.
        const std::wstring timeRoot = joinPath(root, L"rank-mtime\\EDLaunch");
        const std::wstring timeNamed = joinPath(timeRoot, L"Products\\elite-dangerous-odyssey-64");
        const std::wstring timeSku = joinPath(timeRoot, L"Products\\FORC-FDEV-DO-1000");
        check(writeProductFixture(timeNamed, "", "", 2025, 1, 1, 10) &&
                  writeProductFixture(timeSku, "", "", 2026, 10, 23, 12),
              "no-VersionInfo siblings with different exe timestamps created");
        GameInstall pickedMtimeSku;
        check(describeDirWithInstalls(timeRoot, L"Frontier launcher", {}, &pickedMtimeSku) &&
                  pickedMtimeSku.dir == canonicalPath(timeSku),
              "without VersionInfo.txt, newer exe write time picks FORC-FDEV-DO-1000");
        setProductWriteTime(joinPath(timeNamed, L"EliteDangerous64.exe"), 2026, 11, 1, 12);
        GameInstall pickedMtimeNamed;
        check(describeDirWithInstalls(timeRoot, L"Frontier launcher", {}, &pickedMtimeNamed) &&
                  pickedMtimeNamed.dir == canonicalPath(timeNamed),
              "without VersionInfo.txt, newer exe write time picks elite-dangerous-odyssey-64");

        // Valid VersionInfo.txt beats missing VersionInfo.txt among Odyssey siblings.
        check(writeProductFixture(timeSku, "2026.05.01.310000", "Elite: Dangerous", 2026, 5, 1, 12),
              "SKU folder given valid VersionInfo.txt while named folder has none");
        GameInstall validVerWins;
        check(describeDirWithInstalls(timeRoot, L"Frontier launcher", {}, &validVerWins) &&
                  validVerWins.dir == canonicalPath(timeSku),
              "a product with readable VersionInfo.txt beats an Odyssey sibling missing VersionInfo.txt");

        // Odyssey beats non-Odyssey even when the non-Odyssey folder sorts alphabetically first.
        const std::wstring odyRoot = joinPath(root, L"rank-odyssey-first\\EDLaunch");
        const std::wstring horizonsDir = joinPath(odyRoot, L"Products\\elite-dangerous-64");
        const std::wstring odySkuDir = joinPath(odyRoot, L"Products\\FORC-FDEV-DO-1000");
        check(writeProductFixture(horizonsDir, "2026.10.23.334925", "Elite: Dangerous", 2026, 11, 1, 12) &&
                  writeProductFixture(odySkuDir, "2026.01.01.300000", "Elite: Dangerous", 2026, 1, 1, 12),
              "non-Odyssey folder and Odyssey SKU folder created");
        GameInstall pickedOdy;
        check(describeDirWithInstalls(odyRoot, L"Frontier launcher", {}, &pickedOdy) &&
                  pickedOdy.dir == canonicalPath(odySkuDir),
              "Odyssey SKU folder beats alphabetically earlier non-Odyssey folder under describeDirWithInstalls");

        // Legacy filtering in findInstallsUnder / selectProductDir (even if legacy folder has Odyssey-like name).
        auto fakeLegacy = [](const std::wstring& exe) {
            return exe.find(L"elite-dangerous-64\\") != std::wstring::npos;
        };
        const std::vector<GameInstall> filtered =
            findInstallsUnder(odyRoot, L"Frontier launcher", fakeLegacy, false);
        check(filtered.size() == 1 && filtered[0].dir == canonicalPath(odySkuDir),
              "findInstallsUnder filters out legacy installs when a supported install exists");
        check(selectProductDir(odyRoot, fakeLegacy) == canonicalPath(odySkuDir),
              "selectProductDir shares the same filtering and ranking owner");

        const std::wstring onlyLegacyRoot = joinPath(root, L"only-legacy\\EDLaunch");
        const std::wstring onlyLegacyDir = joinPath(onlyLegacyRoot, L"Products\\elite-dangerous-64");
        check(writeProductFixture(onlyLegacyDir, "2022.01.19.280105", "Elite: Dangerous"),
              "legacy-only launcher root created");
        check(findInstallsUnder(onlyLegacyRoot, L"Frontier launcher", fakeLegacy, false).empty(),
              "findInstallsUnder returns empty when only legacy installs exist and keepLegacyWhenOnly is false");
        const std::vector<GameInstall> keptForBrowse =
            findInstallsUnder(onlyLegacyRoot, L"Frontier launcher", fakeLegacy, true);
        check(keptForBrowse.size() == 1 && keptForBrowse[0].dir == canonicalPath(onlyLegacyDir),
              "findInstallsUnder keeps legacy installs when keepLegacyWhenOnly is true so Browse shows the planner refusal");

        // Direct rankInstalls order and stable tie-breaking.
        GameInstall a, b, c, d;
        a.dir = L"A"; a.odyssey = true; a.version = "4.2.1"; a.exeWriteTime = 100;
        b.dir = L"B"; b.odyssey = true; b.version = "4.2"; b.exeWriteTime = 999;
        c.dir = L"C"; c.odyssey = true; c.version = "4.2.0"; c.exeWriteTime = 999;
        d.dir = L"D"; d.odyssey = false; d.version = "9.9.9.9"; d.exeWriteTime = 9999;
        check(!installRanksBefore(a, a) && installRanksBefore(a, b) && !installRanksBefore(b, a) &&
                  !installRanksBefore(b, c) && !installRanksBefore(c, b),
              "installRanksBefore is a strict weak ordering (4.2.1 > 4.2 == 4.2.0)");
        std::vector<GameInstall> list = {d, b, c, a};
        rankInstalls(&list);
        check(list[0].dir == L"A" && list[1].dir == L"B" && list[2].dir == L"C" && list[3].dir == L"D",
              "rankInstalls orders Odyssey > version > exeWriteTime and preserves input order on ties");
    }

    // 3. Frontier fixed-drive fallback probes include X:\EDLaunch and X:\Games\EDLaunch.
    {
        const DWORD drives = GetLogicalDrives();
        std::wstring fixedDrive;
        for (int i = 0; i < 26; ++i) {
            if (!(drives & (1u << i))) continue;
            wchar_t candidate[4] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', 0};
            if (GetDriveTypeW(candidate) == DRIVE_FIXED) {
                fixedDrive = candidate;
                break;
            }
        }
        check(!fixedDrive.empty(), "test host has at least one fixed drive");
        if (!fixedDrive.empty()) {
            const std::vector<std::wstring> roots = frontierLauncherRoots();
            bool hasEdLaunch = false;
            bool hasGamesEdLaunch = false;
            const std::wstring wantDirect = fixedDrive + L"EDLaunch";
            const std::wstring wantGames = fixedDrive + L"Games\\EDLaunch";
            for (const std::wstring& r : roots) {
                if (_wcsicmp(r.c_str(), wantDirect.c_str()) == 0) hasEdLaunch = true;
                if (_wcsicmp(r.c_str(), wantGames.c_str()) == 0) hasGamesEdLaunch = true;
            }
            check(hasEdLaunch && hasGamesEdLaunch,
                  "frontierLauncherRoots includes <drive>\\EDLaunch and <drive>\\Games\\EDLaunch");
        }
    }

    // 4. Sibling product visibility in surveyTarget, statusReport, planInstall, and siblingProductInstalls.
    {
        const std::wstring dupRoot = joinPath(root, L"sibling-visibility\\EDLaunch");
        const std::wstring staleDir = joinPath(dupRoot, L"Products\\elite-dangerous-odyssey-64");
        const std::wstring newerDir = joinPath(dupRoot, L"Products\\FORC-FDEV-DO-1000");
        check(writeProductFixture(staleDir, "2024.08.01.300000", "Elite Dangerous: Odyssey", 2024, 8, 1, 10) &&
                  writeProductFixture(newerDir, "2026.10.23.334925", "Elite Dangerous: Odyssey", 2026, 10, 23, 12),
              "duplicate sibling products fixture created");
        // Add a non-product folder beside them to verify it is ignored.
        makeTree(joinPath(dupRoot, L"Products\\empty-backup"));

        GameInstall staleGame, newerGame;
        check(describeDirWithInstalls(staleDir, L"Frontier launcher", {}, &staleGame) &&
                  describeDirWithInstalls(newerDir, L"Frontier launcher", {}, &newerGame),
              "both sibling folders describe cleanly");

        const PayloadInfo payload = flatPayloadFor(kFlatTemplate);
        Options opt = testOptions();
        opt.scope = "flat";

        // Even a minimal GameInstall carrying only `dir` accurately detects a newer sibling.
        GameInstall minimalStale;
        minimalStale.dir = staleDir;
        minimalStale.source = L"Frontier launcher";
        Survey staleSurvey = surveyTarget(minimalStale);
        check(staleSurvey.siblingProducts.size() == 1 && staleSurvey.newerSiblingProduct &&
                  siblingProductsSummary(staleSurvey) == "FORC-FDEV-DO-1000 (2026.10.23.334925)",
              "surveyTarget populates siblingProducts and newerSiblingProduct even from a minimal GameInstall");
        const std::string staleReport = statusReport(staleSurvey, payload, "flat");
        check(staleReport.find("FORC-FDEV-DO-1000") != std::string::npos &&
                  staleReport.find("looks newer") != std::string::npos,
              "statusReport warns when a newer sibling product folder exists in Products\\");
        const Plan stalePlan = planInstall(staleSurvey, opt, payload);
        bool problemMentionsSibling = false;
        for (const std::string& p : stalePlan.problems) {
            if (p.find("FORC-FDEV-DO-1000") != std::string::npos && p.find("looks newer") != std::string::npos)
                problemMentionsSibling = true;
        }
        check(!stalePlan.blocked && problemMentionsSibling,
              "planInstall surfaces a non-blocking warning in problems when a sibling product looks newer");

        Survey newerSurvey = surveyTarget(newerGame);
        check(newerSurvey.siblingProducts.size() == 1 && !newerSurvey.newerSiblingProduct,
              "surveyTarget marks newerSiblingProduct false when the selected product is the newer one");
        const std::string newerReport = statusReport(newerSurvey, payload, "flat");
        check(newerReport.find("elite-dangerous-odyssey-64") != std::string::npos &&
                  newerReport.find("looks newer") == std::string::npos,
              "statusReport notes an older sibling product folder without warning it looks newer");
        const Plan newerPlan = planInstall(newerSurvey, opt, payload);
        bool newerHasSiblingWarning = false;
        for (const std::string& p : newerPlan.problems) {
            if (p.find("elite-dangerous-odyssey-64") != std::string::npos) newerHasSiblingWarning = true;
        }
        bool newerHasSiblingNote = false;
        for (const std::string& n : newerPlan.notes) {
            if (n.find("elite-dangerous-odyssey-64") != std::string::npos) newerHasSiblingNote = true;
        }
        check(!newerPlan.blocked && !newerHasSiblingWarning && newerHasSiblingNote,
              "planInstall records an informational note (not a warning) when the selected product is the newer sibling");

        // A third sibling verifies ranking + "+1 more" formatting, and legacy filtering drops legacy siblings.
        const std::wstring thirdDir = joinPath(dupRoot, L"Products\\FORC-FDEV-DO-38-IN-40");
        check(writeProductFixture(thirdDir, "2025.06.01.310000", "Elite Dangerous: Odyssey", 2025, 6, 1, 12),
              "third sibling product created");
        const Survey multiSurvey = surveyTarget(staleGame);
        check(multiSurvey.siblingProducts.size() == 2 &&
                  multiSurvey.siblingProducts[0].dir == canonicalPath(newerDir) &&
                  siblingProductsSummary(multiSurvey) == "FORC-FDEV-DO-1000 (2026.10.23.334925), +1 more",
              "multiple siblings rank best-first and format concisely with +N more");
        auto markThirdLegacy = [](const std::wstring& exe) {
            return exe.find(L"FORC-FDEV-DO-38-IN-40\\") != std::wstring::npos;
        };
        const std::vector<GameInstall> nonLegacySibs = siblingProductInstalls(staleDir, markThirdLegacy);
        check(nonLegacySibs.size() == 1 && nonLegacySibs[0].dir == canonicalPath(newerDir),
              "siblingProductInstalls excludes legacy siblings");

        // A sole product folder (with only an empty junk sibling) emits no sibling message.
        const std::wstring soloRoot = joinPath(root, L"solo-visibility\\EDLaunch");
        const std::wstring soloDir = joinPath(soloRoot, L"Products\\FORC-FDEV-DO-1000");
        check(writeProductFixture(soloDir, "2026.10.23.334925", "Elite Dangerous: Odyssey"),
              "solo product fixture created");
        makeTree(joinPath(soloRoot, L"Products\\junk-no-exe"));
        GameInstall soloGame;
        check(describeDirWithInstalls(soloDir, L"Frontier launcher", {}, &soloGame), "solo product describes");
        const Survey soloSurvey = surveyTarget(soloGame);
        const std::string soloReport = statusReport(soloSurvey, payload, "flat");
        check(soloSurvey.siblingProducts.empty() && soloReport.find("Another product folder") == std::string::npos,
              "a sole product folder emits no duplicate-product notice");

        // Sibling directories outside a Products\ parent are not treated as sibling game products.
        const std::wstring customParent = joinPath(root, L"custom-parent");
        const std::wstring customA = joinPath(customParent, L"GameA");
        const std::wstring customB = joinPath(customParent, L"GameB");
        check(writeProductFixture(customA, "2024.08.01.300000", "Elite Dangerous: Odyssey") &&
                  writeProductFixture(customB, "2026.10.23.334925", "Elite Dangerous: Odyssey"),
              "sibling folders outside Products\\ created");
        check(siblingProductInstalls(customA).empty(),
              "siblingProductInstalls ignores neighboring folders that do not sit inside a Products\\ directory");
    }

    removeTree(root);
}
