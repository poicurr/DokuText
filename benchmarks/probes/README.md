# COLRv1画素処理の追加計測

2つのパッチはそれぞれ基準 `3528361aff3811cb354e3d801a12e96639321c60` に単独で適用する。通常のベンチとAPI総時間の測定には元のソースを使う。

- [colrv1-pixel-counts.patch](colrv1-pixel-counts.patch) は `DokuText::rasterizeLine` でSolidの合成分岐、既存gradientのcoverage・解・stop分岐を数える。元の4入力とfixture H/P/J/K/L/Oを32・128pxで実行する。コスト判断に使うのは件数のみ。
- [noto-radial-replay.patch](noto-radial-replay.patch) はNoto 4字の32・128pxに限定する。実描画の有効解で使った点・parameter・出力色を記録し、同心円かつ不透明3 stopのPADの場合に3つのループを計時する。出力配列の確保と照合は各ループの外で行う。`replay_px` 行の `ns` は各反復の求解、sample、補間色のstoreの順。これらを含むベンチ全体・RadialPixelsの時間は通常版と比較しない。

リポジトリルートからPowerShell 7で実行する。通常の全stageベンチのビルド・実行方法は [RasterBaseline.md](../RasterBaseline.md) の再現手順にある。以下の専用作業ディレクトリは新規とする。ベンチの実行時は [比較用入力](../parity/README.md) と同じフォントをルートから解決する。

```powershell
$revision = '3528361aff3811cb354e3d801a12e96639321c60'
$toolchain = 'C:/dev/vcpkg/scripts/buildsystems/vcpkg.cmake'
$installed = (Resolve-Path build/vcpkg_installed).Path
$cpuName = (Get-CimInstance Win32_Processor).Name.Trim()
$d = 'build/radial-diagnostics'
foreach ($mode in 'counts','replay') {
  $file = if ($mode -eq 'counts') { 'colrv1-pixel-counts' } else { 'noto-radial-replay' }
  $n = if ($mode -eq 'counts') { 5 } else { 41 }
  $patch = (Resolve-Path "benchmarks/probes/$file.patch").Path
  $src = "$d/$mode-src"
  git worktree add --detach $src $revision
  if ($LASTEXITCODE) { throw 'worktree' }
  git -C $src apply $patch
  if ($LASTEXITCODE) { throw 'apply' }
  cmake -S $src -B "$d/$mode" -G 'Visual Studio 18 2026' -A x64 "-DCMAKE_TOOLCHAIN_FILE=$toolchain" -DVCPKG_MANIFEST_INSTALL=OFF "-DVCPKG_INSTALLED_DIR=$installed" -DDOKU_TEXT_BUILD_RASTER_BENCH=ON -DDOKU_TEXT_RASTER_PROBES=ON -DDOKU_TEXT_BUILD_TESTS=ON
  if ($LASTEXITCODE) { throw 'configure' }
  cmake --build "$d/$mode" --config Release
  if ($LASTEXITCODE) { throw 'build' }
  ctest --test-dir "$d/$mode" -C Release -R 'Test(ColrAtlas|AppendPlanReuse|LowLevelAtlasUpdate)$' --output-on-failure
  if ($LASTEXITCODE) { throw 'ctest' }
  $process = Get-Process -Id $PID
  $originalAffinity = $process.ProcessorAffinity
  try {
    $process.ProcessorAffinity = [IntPtr]4
    foreach ($batch in 'a','b') {
      & "$d/$mode/Release/DokuTextRasterBench.exe" $n $revision $cpuName > "$d/$mode-$batch.jsonl"
      if ($LASTEXITCODE) { throw 'bench' }
    }
  } finally {
    $process.ProcessorAffinity = $originalAffinity
  }
}
```

通常版のログは各API・状態・フォント・文字列・pxで対応させる。生のstage配列の並びは `calls, median_ns, pixels, bytes, max_width, max_height`。追加計測の `GradCovered`、`RadialValid`、`GradEndpoint`、`GradLerp` 等は該当した画素をcallsに数え、`GradRect` は面積をpixelsに数える。各再生バッチの分位値は各pxの41行をソートし、0始まりの添字4・20・36を使用する。
