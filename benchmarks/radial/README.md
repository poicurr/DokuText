# 不透明Radialの再現手順

Windows x64のPowerShell 7で、候補版のリポジトリルートから実行する。Python 3を使う。追加の実フォントは [parityの入力一覧](../parity/README.md) と同じパスに配置する。両版で同じ作業ディレクトリから同じfixture・実フォントを開く。以下の `$d` は新しいディレクトリを指定し、CMakeには同じRelease toolchainと依存を渡す。

```powershell
$base = 'e086da30d70b1cf59e254e9e5ff46d5f663f0f89'
$candidate = (git rev-parse HEAD).Trim()
$d = 'build/radial-comparison'
$toolchain = 'C:/dev/vcpkg/scripts/buildsystems/vcpkg.cmake'
$installed = (Resolve-Path build/vcpkg_installed).Path
$flags = @('-G','Visual Studio 18 2026','-A','x64',"-DCMAKE_TOOLCHAIN_FILE=$toolchain",'-DVCPKG_MANIFEST_INSTALL=OFF',"-DVCPKG_INSTALLED_DIR=$installed")
New-Item -ItemType Directory $d | Out-Null
git archive --format=tar "--output=$d/base.tar" $base
foreach ($name in 'base','reference-on-src','replay') {
  New-Item -ItemType Directory "$d/$name" | Out-Null
  tar -xf "$d/base.tar" -C "$d/$name"
}
git apply "--directory=$d/reference-on-src" benchmarks/radial/reference-probes.patch
git apply "--directory=$d/replay" benchmarks/probes/noto-radial-replay.patch
git apply "--directory=$d/replay" benchmarks/radial/capture-inputs.patch
# Use the same executable driver for both revisions. Only the ON reference gets counters.
foreach ($name in 'base','reference-on-src') {
  Copy-Item benchmarks/RasterBench.cpp "$d/$name/benchmarks/RasterBench.cpp"
}
$src = @{base="$d/base"; 'base-on'="$d/reference-on-src"; new='.'; 'new-on'='.'; capture="$d/replay"}
foreach ($label in 'base','new','base-on','new-on','capture') {
  $on = if ($label -in 'base-on','new-on','capture') { 'ON' } else { 'OFF' }
  cmake -S $src[$label] -B "$d/build-$label" @flags -DDOKU_TEXT_BUILD_RASTER_BENCH=ON "-DDOKU_TEXT_RASTER_PROBES=$on" -DDOKU_TEXT_BUILD_TESTS=ON
  if ($LASTEXITCODE) { throw 'configure' }
  cmake --build "$d/build-$label" --config Release --target DokuTextRasterBench
  if ($LASTEXITCODE) { throw 'build' }
}
```

## 格納処理と初期化の再生

基準版で補間済みのfloat RGBAと実際に返した4 byteを採取する。入力ファイルは10,437レコード、208,740 B、同環境のSHA-256は `e70105f2326e8a9a702022d70794bbe2c45afdf19f9c2d6d646ccca98cb45964`。一度生成した同じファイルを両順の入力に使う。以下の `cl` はx64 MSVCのDeveloper PowerShellから実行する。

```powershell
$cpu = (Get-CimInstance Win32_Processor).Name.Trim()
(Get-Process -Id $PID).ProcessorAffinity = [IntPtr]4
& "$d/build-capture/Release/DokuTextRasterBench.exe" 3 $base $cpu > "$d/capture.jsonl"
if ($LASTEXITCODE) { throw 'capture' }
cl /nologo /std:c++20 /O2 /Ob2 /DNDEBUG /MD /EHsc /utf-8 /Isrc benchmarks/radial/StoreReplay.cpp "/Fo$d/store.obj" "/Fe$d/store.exe"
if ($LASTEXITCODE) { throw 'compile replay' }
foreach ($order in 'forward','reverse') {
  & "$d/store.exe" noto-radial-inputs.bin $order > "$d/store-$order.csv"
  if ($LASTEXITCODE) { throw 'replay or bytes' }
}
```

各行は iteration、参照store・二分探索store・区間表store・区間表生成・二分探索表生成のns、各生成での参照関数の評価回数。出力用配列は事前確保し、各ループ後に結果を全色照合する。格納の実行順を反転する。初期化の計時順は毎回、区間表→二分探索表。参照storeは基準のclamp・非premul化・byte変換と同じ式を使う。[再生ソース](StoreReplay.cpp)

## API、分布、実行量

```powershell
python benchmarks/radial/measure.py $d $candidate $cpu "$d/main.jsonl.gz"
python benchmarks/radial/measure.py --repeat-off $d $candidate $cpu "$d/repeat.jsonl.gz"
python benchmarks/radial/measure.py --paired-32 $d $candidate $cpu "$d/paired32.jsonl.gz"
$env:PYTHONIOENCODING = 'utf-8'
python benchmarks/radial/summarize.py "$d/main.jsonl.gz" "$d/repeat.jsonl.gz" "$d/paired32.jsonl.gz" > "$d/summary.csv"
```

`main` にA/BのOFFと両版のON、プロセスごとの初回・2回目のshaping済みrasterが入る。`repeat` はC/DのOFF。A/Cは基準→候補、B/Dは候補→基準。`paired32` はInter・Notoの32pxに絞った12組で、AB・BAを交互に実行する。各通常ケースでウォームアップ3回・41サンプル、初回利用ケースは毎回新規system。分位値はソートして0始まりの添字4・20・36を採る。集計スクリプトはOFF分位値を再計算し、ONの全150ケースで版間の全stageの回数・画素・バイト・最大寸法、追加件数・ページ数・upload計画数を照合する。保存済みの圧縮JSONLもそのまま引数にできる。

## 回帰検査

候補の `build-new` と `build-new-on` それぞれで以下を実行する。

```powershell
foreach ($name in 'new','new-on') {
  cmake --build "$d/build-$name" --config Release --target DokuTextTestOpaqueRadialEncoder DokuTextTestColrAtlas DokuTextTestAppendPlanReuse DokuTextTestLowLevelAtlasUpdate
  ctest --test-dir "$d/build-$name" -C Release -R 'DokuTextTest(OpaqueRadialEncoder|ColrAtlas|AppendPlanReuse|LowLevelAtlasUpdate)$' --output-on-failure
}
```

公開APIの比較には [parity](../parity/README.md) のCMake手順を使い、ライブラリのソースをそれぞれ `$d/base` と候補のルートにする。各実行ファイルで通常のキャプチャと `dokutext-parity OUTPUT_DIR --radial` を別ディレクトリへ出力し、前者は `compare.py BASE_DIR NEW_DIR`、後者は `compare.py --radial BASE_DIR NEW_DIR` で照合する。Radial追加分の文字列は単行 `mno`、段落 `mn\no`（中央は改行）、32/101/128px、foregroundはRGBA（231,79,24,A）のAを255/254/128/0とする。使用した拡張colr.ttfのSHA-256は `6bd75961096a91c926fecb8a992ec562c36991cb0830fd5db0335fe8012fd053`。
