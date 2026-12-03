# Solid の一般 source-over を実入力で再生する

**次の実装対象は、`blendSolid()` のpaintごとにsource RGBを一度linearへdecodeし、一般合成で使い回す変更とする。** Noto 128pxの同じpaint順・入力列で、一般合成全体の中央値は正順で289.6 → 257.6 µs、逆順で287.8 → 255.0 µsだった。32pxでも両順で72.9 → 64.9 µsだった。製品への採用可否は、実装後にプローブOFFの実APIで判定する。

## 実描画の分岐

基準は `49280c48cf3ef6f1d9024f5f1f1a460a0f1bd3f6`。shaping済みの `DokuText::rasterizeLine` を各条件・各順で1回呼び、全Solid paintを採取した。Notoの入力は `😀🌈🍎🚀`、fixtureは `GABHJLTU`。palette 0、foreground未指定。実グリフ描画数はそれぞれ4回と8回で、ベンチが描画種別・結果を検査する。

| 入力 | Solid paint | clip走査 | coverage 0 | sourceOver呼出 | 実効α 0 | 宛先α 0 | 実効α 1 | 一般合成 | 一般・RGB同値ch | 一般・再encode ch |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Noto 32px | 47 | 10,346 | 5,098 | 5,248 | 0 | 2,457 | 1,595 | 1,196 | 114 | 3,474 |
| Noto 128px | 47 | 152,707 | 81,676 | 71,031 | 0 | 36,454 | 29,877 | 4,700 | 399 | 13,701 |
| fixture 32px | 5 | 1,190 | 0 | 1,190 | 0 | 1,120 | 54 | 16 | 48 | 0 |
| fixture 128px | 5 | 18,046 | 0 | 18,046 | 0 | 16,966 | 1,014 | 66 | 198 | 0 |

既存の [Solid画素分岐診断](../probes/colrv1-pixel-counts.patch) の分類を使い、実効αを製品と同じ浮動小数点式で判定した。宛先α 0かつ実効α 1は、先に成立する宛先α 0に計上する。各実行で「走査＝coverage 0＋呼出」「呼出＝実効α 0＋宛先α 0＋実効α 1＋一般」「3×一般＝同値ch＋再encode ch」を検査した。既存の製品コードのON計測でSolidループ全体の中央値はNoto 32／128pxで135.3／1,009.0 µs、fixtureで7.6／110.2 µs。これには直接格納やmask参照も入る。[基準のstageログ](../baselines/single-glyph-cluster-windows-x64.jsonl.gz) の `new / ON / DokuText::rasterizeLine / shaped`。

## 再生時間

各値はµs、**中央値［p10–p90］**。Aは表の列順、Bはその逆順。各順を別プロセスで実行し、各入力でウォームアップ3回、測定41回。分位点は昇順の5、21、37番目。fixtureのencode対象は0件であり、ログの0は未実行を表す。

| 入力・順 | 従来全体 | linear計算 | 最終encode | 境界表版全体 | paint別・従来全体 | paint別・事前decode全体 |
|---|---:|---:|---:|---:|---:|---:|
| Noto 32 A | 72.6 [72.1–76.8] | 10.5 [10.5–10.6] | 46.5 [46.2–48.3] | 53.0 [50.5–56.6] | 72.9 [72.5–75.5] | 64.9 [64.5–67.0] |
| Noto 32 B | 72.5 [72.1–74.9] | 10.6 [10.5–10.6] | 45.3 [45.2–48.1] | 52.9 [51.4–59.1] | 72.9 [72.6–77.8] | 64.9 [64.5–67.3] |
| Noto 128 A | 289.2 [285.7–301.0] | 41.3 [41.1–43.6] | 180.0 [178.4–199.4] | 294.6 [292.1–303.2] | 289.6 [286.3–300.6] | 257.6 [255.1–276.4] |
| Noto 128 B | 286.7 [284.0–293.6] | 41.2 [41.0–41.4] | 178.3 [177.1–185.1] | 295.3 [292.0–304.6] | 287.8 [284.8–293.1] | 255.0 [253.4–261.5] |
| fixture 32 A | 0.2 [0.1–0.2] | 0.1 [0.1–0.2] | — | 0.2 [0.1–0.2] | 0.2 [0.1–0.2] | 0.1 [0.1–0.2] |
| fixture 32 B | 0.1 [0.1–0.2] | 0.1 [0.1–0.2] | — | 0.2 [0.1–0.2] | 0.1 [0.1–0.2] | 0.1 [0.1–0.2] |
| fixture 128 A | 0.5 [0.4–0.6] | 0.4 [0.3–0.5] | — | 0.6 [0.5–0.7] | 0.5 [0.4–0.6] | 0.4 [0.3–0.4] |
| fixture 128 B | 0.5 [0.4–0.5] | 0.4 [0.3–0.4] | — | 0.5 [0.5–0.6] | 0.4 [0.4–0.5] | 0.3 [0.3–0.4] |

一般合成に入った5,978画素について、変更前の宛先RGBA、source RGBA、float coverage、呼出直後の宛先RGBAを記録した。両順で入力・期待出力のダイジェストが一致。全体再生の各版、および分解区間の出力から再構成したRGBAを実描画の4 byteと比較し、**不一致0**。確保、採取、宛先のリセット、結果照合、境界表の構築、ログ出力は再生タイマーの外。事前decode自体は計時内。時計は画素ループの前後だけで読む。

linear計算はcoverage適用、宛先alphaとの合成、RGB比較、異なるチャンネルの2回のLUT参照・加重平均、alpha丸め、結果の一時配列への格納を含む。最終encodeは、そのlinear値を密に並べて現行 `srgbChannel()` を呼びbyteを格納する独立したループ。各区間はアクセス順・中間結果の格納方法が異なるので時間は加算しない。一般合成の実描画中の自己時間、`pow` 単体の寄与、実APIの短縮量は **UNKNOWN**。

## 次に変更する処理

| 候補 | 省ける仕事 | 維持する画素契約 | 判断 |
|---|---|---|---|
| **Solidのsource decodeをpaint単位にする** | Noto 128pxではsource LUT参照が13,701回から47 paint × 3 = 141回、32pxでは3,474回から141回になる。いずれもコード上の回数。 | 解決済みsource byteから同じ256要素LUTを引く。coverage適用順、直接格納時の元RGB、同値chのbyte、宛先decode、linear-lightの演算順、alphaとRGBの丸めを保つ。 | **次に実装。** paint順を揃えた対照で両サイズ・両順とも短縮。paint内の一時RGB 3値で実現できる。 |
| 一般合成の異値chだけ既存の境界表でencode | Noto 128pxで13,701回、32pxで3,474回の現行encodeを表検索に置換する。 | 現行byte遷移境界の一致、straight RGBA、同値ch・直接格納の分岐を維持する。 | 32pxでは短縮したが、128pxでは両順とも中央値が増加した。単独encodeに時間が掛かっても、既存の検索方式を第一候補にはできない。 |

同一paintで実際に変更されたsourceチャンネルの種類数はNoto 32／128pxで112／109、fixtureでいずれも0。採った事前decode案は条件管理を加えず全paintの全3チャンネルを読む。fixtureでは5 paint × 3 = 15回の追加仕事になる。次の実API比較はこの対照、小さいサイズ、初回LUT利用を含める。今回の再生は一般合成画素だけを扱い、混在する直接格納やcoverage 0の走査は含まない。キャッシュミス数・CPU命令数は未測定。

## 再現

Windows x64、AMD Ryzen 5 3600、affinity mask 4、単一スレッド。VS 18、MSVC 19.52.37029.0、CMake Release（/O2、浮動小数点は既定）、FreeType 2.14.3、HarfBuzz 14.2.1。SHA-256はfixtureが `6bd75961096a91c926fecb8a992ec562c36991cb0830fd5db0335fe8012fd053`、NotoColorEmoji-Regular.ttfが `69f216a4ec672bb910d652678301ffe3094c44e5d03276e794ef793d936a1f1d`。下記はこの構成のPowerShell。成果物を持つリポジトリのルートから実行し、Notoを `fonts/Noto_Color_Emoji/` に配置する。

```powershell
$base = '49280c48cf3ef6f1d9024f5f1f1a460a0f1bd3f6'
$study = "$PWD/benchmarks/solid"
$src = "$PWD/build/solid-repro-src"
$bin = "$PWD/build/solid-repro-on"
git worktree add --detach $src $base
git -C $src apply "$study/capture.patch"
Copy-Item "$study/SolidReplay.hpp" "$src/benchmarks/"
cmake -S $src -B $bin -G 'Visual Studio 18 2026' -A x64 -DCMAKE_TOOLCHAIN_FILE=C:/dev/vcpkg/scripts/buildsystems/vcpkg.cmake -DVCPKG_MANIFEST_INSTALL=OFF "-DVCPKG_INSTALLED_DIR=$PWD/build/vcpkg_installed" -DDOKU_TEXT_BUILD_TESTS=ON -DDOKU_TEXT_BUILD_RASTER_BENCH=ON -DDOKU_TEXT_RASTER_PROBES=ON
cmake --build $bin --config Release --target DokuTextRasterBench
(Get-Process -Id $PID).ProcessorAffinity = [IntPtr]4
foreach ($order in 'forward','reverse') {
    & "$bin/Release/DokuTextRasterBench.exe" 41 $base 'AMD Ryzen 5 3600 6-Core Processor' "--solid-$order" > "$bin/$order.jsonl"
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
}
python "$study/summarize.py" "$bin/forward.jsonl" "$bin/reverse.jsonl"
```

保存済みの[生ログ](../baselines/solid-source-over-windows-x64.jsonl.gz)は `python benchmarks/solid/summarize.py benchmarks/baselines/solid-source-over-windows-x64.jsonl.gz` で再集計できる。8条件・順の分岐集計と328反復の時間を含む。採取パッチと再生コードはベンチ用worktreeだけに適用する。製品ターゲットのソース差分は0件。
