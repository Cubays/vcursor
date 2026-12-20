# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Sweep: no test script posts a clipboard-writing command to an app from outside vcursor.
# Why: an app that copies while its session is not virtual writes the OWNER's real clipboard. A status read before the post proves nothing (the state can change
# between the read and the moment the app handles the message), so the rule is structural: the only clipboard commands a test may give an app are
#   * through vcursor itself (`vcursor menu ...`: attaches first, the post is gated on the session), or
#   * sent by the DLL's own drain (`_sim clipgapcmd=`: the state is Draining and cannot change until the send has been handled).
# What a script may post itself (PostCmd / WM_COMMAND 0x111) is therefore limited to menu items that do not write the clipboard (SafeItems) and to the
# fixed ids of test-contract.ps1 (AllowedRaw). Anything else, or a post whose id cannot be traced to a MenuId() of a safe item, fails.
# The id of a PostCmd is the variable's LAST assignment before the post, in text order (an earlier or a later assignment says nothing about it; a reassignment from
# anything but a MenuId() lookup is a failure). In a script that names a message-posting API (PostMessage / SendMessage / ...) the number 273 (WM_COMMAND, decimal) on
# any line fails, and so do WM_CUT / WM_COPY / WM_PASTE (0x300 / 0x301 / 0x302, decimal 768-770): the first two write the clipboard, and WM_PASTE is refused as well
# on purpose: it is a read, but outside vcursor it reads whatever clipboard is current (the owner's real one when the session is not virtual) into the app, and no
# test needs it (a paste goes through vcursor: `key ctrl+v`, attached).
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\check-no-clip-posts.ps1 [-SelfTest]
# Exit 0 = clean (and, with -SelfTest, the checker flags every seeded violation and passes every seeded good script), 1 = a violation / the checker is blind.
param([switch]$SelfTest)
$ErrorActionPreference = "Stop"
$SafeItems = @("Clipboard paste", "OLE clipboard paste", "OLE is current clipboard?", "Clipboard listener remove", "Busy 700 ms")   # read-only / not clipboard
$AllowedRaw = @{ "test-contract" = @("225", "202", "280", "283", "284") }   # by file name without the extension; ID_DPI_PROBE, ID_FILE_EXIT, ID_CHILD_THREAD, ID_REUSE_A, ID_REUSE_B of test-contract

function Find-ClipPostViolations([string]$name, [string]$text) {
    $bad = @()
    $key = $name -replace "\.\w+$", ""
    $assigns = @()   # every assignment to a variable, in text order: the menu item when the value is a MenuId() lookup, else $null
    foreach ($m in [regex]::Matches($text, '\$(\w+)\s*[-+*/%]?=(?!=)\s*([^;\r\n]*)')) {
        $item = if ($m.Groups[2].Value -match '^\[\w+\]::MenuId\([^)]*,\s*"([^"]+)"\s*\)') { $Matches[1] } else { $null }
        $assigns += [pscustomobject]@{ At = $m.Index; Var = $m.Groups[1].Value; Item = $item }
    }
    $at = 0
    while (($i = $text.IndexOf("PostCmd(", $at)) -ge 0) {
        $at = $i + 8
        if ($text.Substring([Math]::Max(0, $i - 25), [Math]::Min(25, $i)) -match "bool\s+$") { continue }   # the C# definition
        $depth = 1; $j = $at; $lastComma = -1
        while ($j -lt $text.Length -and $depth -gt 0) {
            $c = $text[$j]
            if ($c -eq '(') { $depth++ } elseif ($c -eq ')') { $depth-- } elseif ($c -eq ',' -and $depth -eq 1) { $lastComma = $j }
            $j++
        }
        $arg = if ($lastComma -gt 0) { $text.Substring($lastComma + 1, $j - 2 - $lastComma).Trim() } else { "" }
        if ($arg -notmatch '^\$(\w+)$') { $bad += "${name}: PostCmd with an id that is not a variable ($arg)"; continue }
        $var = $Matches[1]
        $prev = @($assigns | ? { $_.Var -eq $var -and $_.At -lt $i })
        if (-not $prev.Count) { $bad += "${name}: PostCmd(`$$var): the id is not read from a MenuId() in this script (before this post)"; continue }
        $item = $prev[-1].Item
        if ($null -eq $item) { $bad += "${name}: PostCmd(`$$var): the id was last assigned from something other than a MenuId() lookup"; continue }
        if ($SafeItems -notcontains $item) { $bad += "${name}: PostCmd(`$$var) posts the menu item '$item', which is not on the read-only list" }
    }
    $posts = $text -match '(?i)\b(?:PostMessage|SendMessage|SendNotifyMessage|PostThreadMessage)\w*'   # the script can send window messages at all
    $n = 0
    foreach ($line in ($text -split "`n")) {
        $n++
        if ($line -match "public static bool PostCmd") { continue }
        if ($line -match '(?i)\b0x0*111\b') {
            $ok = $false
            if ($AllowedRaw.ContainsKey($key) -and $line -match '(?i)0x0*111\s*,\s*\[IntPtr\](\d+)') { $ok = $AllowedRaw[$key] -contains $Matches[1] }
            if (-not $ok) { $bad += "${name}:${n}: a raw WM_COMMAND (0x111) post: $($line.Trim())" }
        }
        if (-not $posts) { continue }
        if ($line -match '(?<![\w.])273(?![\w.])') { $bad += "${name}:${n}: a raw WM_COMMAND (273) post: $($line.Trim())" }
        if ($line -match '(?i)\b0x0*30[012]\b|(?<![\w.])(?:768|769|770)(?![\w.])') { $bad += "${name}:${n}: WM_CUT / WM_COPY / WM_PASTE (0x300-0x302) to a window: $($line.Trim())" }
    }
    return $bad
}

if ($SelfTest) {
    $fail = 0
    function Expect([string]$what, [string]$name, [string]$text, [bool]$flag) {
        $r = @(Find-ClipPostViolations $name $text)
        $ok = ($r.Count -gt 0) -eq $flag
        if (-not $ok) { $script:fail++ }
        Write-Host ("{0} selftest: {1}{2}" -f $(if ($ok) { "PASS" } else { "FAIL" }), $what, $(if ($r.Count) { " -> $($r[0])" } else { "" }))
    }
    $pre = '$cp = [TS]::MenuId([IntPtr][int64]$t.Hwnd, "File", "ITEM")' + "`n"
    $post = '[void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $cp)'
    Expect "posting 'Clipboard copy' is flagged" "x" ($pre.Replace("ITEM", "Clipboard copy") + $post) $true
    Expect "posting 'OLE clipboard copy' is flagged" "x" ($pre.Replace("ITEM", "OLE clipboard copy") + $post) $true
    Expect "posting 'SetClipboardData without open' is flagged" "x" ($pre.Replace("ITEM", "SetClipboardData without open") + $post) $true
    Expect "posting 'Clipboard listener add' is flagged" "x" ($pre.Replace("ITEM", "Clipboard listener add") + $post) $true
    Expect "a status read before the post does not help" "x" ($pre.Replace("ITEM", "Clipboard copy") + '$st = VC "status" @("status"); if ($st.Text -match "draining") { ' + $post + ' }') $true
    Expect "a post with a literal id is flagged" "x" '[void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, 250)' $true
    Expect "a post of an id that was not read from a MenuId is flagged" "x" '[void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $someId)' $true
    Expect "a raw PostMessageW WM_COMMAND (0x111) with an unknown id is flagged" "x" '[void][K]::PostMessageW($h, 0x111, [IntPtr]250, [IntPtr]::Zero)' $true
    Expect "a raw WM_COMMAND (0x0111, any case) in another file is flagged" "test-batch2" '[K]::PostMessageW($h, 0X0111, [IntPtr]225, [IntPtr]::Zero)' $true
    Expect "a decimal WM_COMMAND (273) is flagged" "x" '[void][K]::PostMessageW($h, 273, [IntPtr]250, [IntPtr]::Zero)' $true
    Expect "posting 'Clipboard paste' (a read) is fine" "x" ($pre.Replace("ITEM", "Clipboard paste") + $post) $false
    Expect "posting 'Clipboard listener remove' is fine" "x" ($pre.Replace("ITEM", "Clipboard listener remove") + $post) $false
    Expect "reading the ids of the writers without posting them is fine (the drain seam takes them)" "x" ($pre.Replace("ITEM", "Clipboard copy") + 'VC "arm" @("raw", "_sim", "clipgapcmd=0x1:$cp")') $false
    Expect "test-contract's ID_DPI_PROBE (225) is fine" "test-contract" '[void][K]::PostMessageW($h, 0x111, [IntPtr]225, [IntPtr]::Zero)' $false
    Expect "WM_SYSCOMMAND (0x112) is not a command post" "x" '[void][K]::PostMessageW($h, 0x112, [IntPtr]0xF030, [IntPtr]::Zero)' $false
    # assignments in order, 273 on another line, WM_CUT / WM_COPY / WM_PASTE
    $safe = $pre.Replace("ITEM", "Busy 700 ms").Replace('$cp', '$id'); $bad1 = $pre.Replace("ITEM", "Clipboard copy").Replace('$cp', '$id')
    Expect "post of a writer id, then the variable is reassigned to a safe item (the old checker kept only the last assignment)" "x" ($bad1 + '[void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $id)' + "`n" + $safe) $true
    Expect "post after the variable was reassigned to a safe item is fine" "x" ($bad1 + $safe + '[void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $id)') $false
    Expect "post after the variable was reassigned from a literal is flagged" "x" ($safe + '$id = 250' + "`n" + '[void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $id)') $true
    Expect "post after the variable was reassigned from another variable is flagged" "x" ($safe + '$id = $other' + "`n" + '[void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $id)') $true
    Expect "post after a writer id replaced a safe one is flagged" "x" ($safe + $bad1 + '[void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $id)') $true
    Expect "post before the variable is ever assigned is flagged" "x" ('[void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $id)' + "`n" + $safe) $true
    Expect "decimal 273 held in a variable on another line is flagged" "x" ('$m = 273' + "`n" + '[void][K]::PostMessageW($h, $m, [IntPtr]250, [IntPtr]::Zero)') $true
    Expect "decimal 273 passed to a helper on another line is flagged" "x" ('function Step($m) { [void][K]::SendMessageW($h, $m, [IntPtr]0, [IntPtr]::Zero) }' + "`n" + 'Step 273') $true
    Expect "the number 273 in a script that sends no window message is fine" "x" '$rows = 273' $false
    Expect "WM_COPY (0x301) to an edit control is flagged" "x" '[void][K]::PostMessageW($edit, 0x301, [IntPtr]::Zero, [IntPtr]::Zero)' $true
    Expect "WM_CUT (0x300) to an edit control is flagged" "x" '[void][K]::SendMessageW($edit, 0x0300, [IntPtr]::Zero, [IntPtr]::Zero)' $true
    Expect "WM_PASTE (0x302) is flagged too (see the header)" "x" '[void][K]::PostMessageW($edit, 0x302, [IntPtr]::Zero, [IntPtr]::Zero)' $true
    Expect "WM_COPY as decimal (769) on another line is flagged" "x" ('$w = 769' + "`n" + '[void][K]::PostMessageW($edit, $w, [IntPtr]::Zero, [IntPtr]::Zero)') $true
    Expect "WM_USER+2 (0x0402) is fine" "x" '[void][K]::PostMessageW($h, 0x0402, [IntPtr]::Zero, [IntPtr]::Zero)' $false
    Expect "WM_CLOSE (0x10) is fine" "x" '[void][TC]::PostMessageW($h, 0x10, [IntPtr]::Zero, [IntPtr]::Zero)' $false
    Expect "0x301 as a colour in a script that sends no window message is fine" "x" '$c = 0x301' $false
    if ($fail) { Write-Host "$fail selftest case(s) failed: the checker is blind"; exit 1 }
}

$root = Split-Path $PSScriptRoot -Parent
$files = @(Get-ChildItem (Join-Path $root "tools"), (Join-Path $root "mcp") | ? { $_.Extension -in ".ps1", ".py" })   # no glob in the text: the real-input hook would expand it and follow every script
$all = @()
foreach ($f in $files) {
    if ($f.FullName -eq $PSCommandPath) { continue }   # the fixtures above spell the patterns out
    $all += @(Find-ClipPostViolations $f.Name ([IO.File]::ReadAllText($f.FullName)))
}
foreach ($b in $all) { Write-Host "FAIL $b" }
Write-Host ("{0} sweep: {1} script files, {2} violation(s)" -f $(if ($all.Count) { "FAIL" } else { "PASS" }), $files.Count, $all.Count)
exit $(if ($all.Count) { 1 } else { 0 })
