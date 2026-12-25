# ifcover

ファイラーや画像ビューアなどの Susie プラグイン対応ソフトに登録し、PDF・電子書籍・CAD・デザインデータ・Office 文書・書庫・カメラ RAW・音声／動画ファイルの表紙やサムネイルを表示するための Susie 画像プラグイン（`00IN`）です。

64bit版（`ifcover.sph`）と 32bit版（`ifcover.spi`）の両方に対応しています。

## 動作確認環境

- [Paper Plane xUI（PPx）](https://toro.d.dooo.jp/)

## 対応形式

| 種別 | 拡張子 | 取得する画像 |
|---|---|---|
| PDF / Illustrator | `.pdf` / `.ai` | 1ページ目（`.ai` は PDF 互換データ） |
| EPUB | `.epub` | 表紙画像（OPF / XHTML から検索・外部 DLL 不要） |
| Kindle 形式 | `.azw3` / `.mobi` / `.azw` / `.prc` | 表紙画像（外部 DLL 不要） |
| FictionBook 2 | `.fb2` | `<coverpage>` の表紙画像（外部 DLL 不要） |
| AutoCAD 図面 | `.dwg` / `.dxf` | DWG: 埋め込み PNG / BMP、DXF: 埋め込みサムネイルまたは主要 2D 図形の簡易線画（外部 DLL 不要） |
| デザイン / 3D | `.psd` / `.psb` / `.blend` | PSD / PSB: 埋め込み JPEG サムネイル、Blender: 非圧縮 `.blend` の `TEST` ブロック RGBA サムネイル（外部 DLL 不要） |
| Office 文書 | `.docx` / `.xlsx` / `.pptx` / `.odt` / `.ods` / `.odp` | ファイル内の埋め込みサムネイルのみ（外部 DLL 不要） |
| 書庫 | `.zip` / `.cbz` / `.rar` / `.cbr` / `.7z` / `.cb7` / `.cbt` / `.tar` / `.lzh` / `.lha` | 表紙優先または先頭画像（通常の ZIP / CBZ は外部 DLL 不要） |
| カメラ RAW | `.dng` / `.cr2` / `.cr3` / `.crw` / `.nef` / `.nrw` / `.arw` / `.sr2` / `.srf` / `.orf` / `.rw2` / `.raf` / `.pef` / `.rwl` / `.srw` / `.x3f` / `.mrw` / `.mdc` / `.dcr` / `.k25` / `.kdc` / `.erf` / `.iiq` / `.3fr` / `.fff` / `.mef` / `.mos` / `.rmf` / `.sti` / `.raw` | 埋め込みプレビュー画像（EXIF 向き補正あり・外部 DLL 不要）。埋め込みがない場合や別形式は代替処理へ回す |
| 音声ファイル | `.mp3` / `.flac` / `.m4a` / `.m4b` / `.ogg` / `.opus` / `.wma` / `.wav` / `.aif` / `.aiff` / `.dsf` / `.wv` / `.ape` / `.mpc` / `.mka` | 埋め込みカバーアート（フロントカバー優先・外部 DLL 不要） |
| 動画ファイル | `.mp4` / `.m4v` / `.mov` / `.mkv` / `.webm` | 埋め込みカバーアートのみ（フレーム抽出は非対応・外部 DLL 不要） |

- 書庫内の対応画像形式: JPEG / PNG / BMP / GIF / TIFF / ICO / WebP / AVIF / HEIC / HEIF / JXL
- 拡張子とファイル先頭の識別子の両方で判定するため、`.jar` や `.apk` などの ZIP 構造ファイルは対象外になります。
- Office 文書は埋め込みサムネイル（`docProps/thumbnail.*` / `Thumbnails/thumbnail.*`）のみを対象とし、文書内の挿絵は表示しません。埋め込みサムネイルがないファイルはスキップされます。

## 主な仕様

- **一時ファイル不使用**: 読み込み・展開・画像変換をすべてメモリ上で完結させます。読み取り専用ファイルでも動作します。
- **無ダイアログ動作**: パスワード付き PDF や暗号化書庫、分割書庫では入力ダイアログを表示せず、読み込み失敗として終了します。
- **Susie API 対応**: `GetPluginInfo` / `GetPluginInfoW` / `IsSupported` / `IsSupportedW` / `GetPictureInfo` / `GetPictureInfoW` / `GetPicture` / `GetPictureW` / `GetPreview` / `GetPreviewW` / `ConfigurationDlg`（ディスク入力・メモリ入力の両対応）。
- **ZIP 系ファイルの直接読み込み**:
  - 無圧縮（Store）および Deflate 圧縮の ZIP / CBZ / EPUB / Office 文書は、内蔵の ZIP リーダーで `7z.dll` を使わず直接展開します（ZIP64・UTF-8 / Shift-JIS ファイル名対応）。
  - Deflate64 / LZMA などの特殊圧縮や解析できない ZIP のみ `7z.dll` へ回します。
- **EPUB 表紙検索順**:
  1. `META-INF/container.xml` から `.opf` を特定（ない場合は書庫内の `.opf` を使用）
  2. EPUB 3 の `properties="cover-image"` 属性
  3. EPUB 2 の `<meta name="cover">` が指す `<item>`
  4. `id="cover"` / `id="cover-image"` の `<item>`
  5. 表紙項目や先頭 `<spine>` が XHTML / SVG の場合は、その中の `<img>` / `<image>` を参照
  6. 見つからない場合は表紙ファイル名優先または並び順の先頭画像を使用
- **AZW3 / MOBI 表紙検索**:
  - PalmDB（`BOOKMOBI`）のレコード 0（および複合形式の KF8 `BOUNDARY` 後続ヘッダ）から EXTH タグ `201`（`CoverOffset`）→ `202`（`ThumbOffset`）→ 先頭画像レコードの順に表紙を取得します。
  - DRM 保護により表紙レコードまで暗号化されているファイルは、読み込み失敗としてダイアログなしで終了します。
- **FB2 表紙検索**:
  - `<coverpage>` 内の `<image>` が指す `<binary>`（base64）を展開して表示します（指定がない場合は先頭の画像 `<binary>` を使用）。
- **DWG / DXF 表示**:
  - `.dwg`: AutoCAD R13〜2025（`AC1012`〜`AC1032`）のヘッダから埋め込みプレビュー（PNG / BMP）を取り出します。
  - `.dxf`: `THUMBNAILIMAGE` セクションがあればそれを取り出し、無ければ ASCII DXF の主要 2D 図形（`LINE` / `LWPOLYLINE` / `POLYLINE` / `CIRCLE` / `ARC` / `ELLIPSE` / `SPLINE` / `SOLID` / `3DFACE` / `INSERT`）を簡易線画で描画します（文字・ハッチング・Binary DXF は非対応）。
- **PSD / PSB / Blender 表示**:
  - `.psd` / `.psb`: Image Resource Block（ID `1036` / `1033`）から埋め込み JPEG サムネイルを取り出します。
  - `.blend`: 非圧縮 `.blend` の先頭付近にある `TEST` ブロックから RGBA サムネイルを取り出し、白背景に合成して表示します。
- **カメラ RAW プレビュー表示**:
  - TIFF / EXIF（SubIFD・MakerNote 含む）、Canon CR3（ISOBMFF）、Fujifilm RAF、Panasonic RW2、Olympus ORF、Canon CRW、Minolta MRW、Sigma X3F の各コンテナから、最も解像度の高い埋め込みプレビューを直接読み出して表示します（ファイル全体は読み込まず、必要な範囲のみ参照します）。
  - EXIF の向き情報（Orientation 1〜8）に従って回転・反転を自動補正します。
  - 埋め込みプレビューが JPEG 以外の形式（PNG / WebP / HEIC 等）や、埋め込みプレビューが存在しない RAW の場合は、WIC → 他の Susie プラグイン → ImageMagick の順に代替処理へ回します。
- **音声／動画カバーアート表示**:
  - MP3（ID3v2.2 `PIC` / ID3v2.3・v2.4 `APIC`）、FLAC（`METADATA_BLOCK_PICTURE` / Vorbis Comment）、M4A / M4B / MP4 / M4V / MOV（`moov` → `udta` → `meta` → `ilst` → `covr`）、Ogg Vorbis / Opus（Vorbis Comment 内の `METADATA_BLOCK_PICTURE` / `COVERART`）、WMA（ASF の拡張コンテンツ説明・メタデータライブラリ内の `WM/Picture`）、WAV / AIFF（`ID3 ` チャンク）、DSF（ID3v2）、WV / APE / MPC（APEv2 タグ）、MKV / MKA / WEBM（Matroska `Attachments`、`SeekHead` 経由の直接参照対応）から埋め込みカバーアートを取り出します。
  - 複数の画像が埋め込まれている場合はフロントカバー（type 3 や `cover` / `front` 名）を優先し、カバーアートがないファイルは読み込み失敗としてスキップします。
- **書庫内画像の選び方**:
  - `__MACOSX/`、ドット始まりの隠しファイル（`.DS_Store` / `._*` 等）、`Thumbs.db`、`desktop.ini`、暗号化エントリは除外します。
  - `PreferCoverName=1`（既定）時は、`cover` / `folder` / `front` / `title` / `hyoushi` / `表紙` を含むファイル名を表紙候補として優先します。
  - 並び順（`SortOrder`）は数値順（`natural`、既定）・文字順（`name`）・書庫格納順（`archive`）から選択できます。
  - `UnRAR64.dll` / `UnRAR.dll` 使用時は書庫全体を走査せず、先頭にある有効な画像1枚を展開した時点で書庫を閉じます。
  - `7z.dll` 使用時でも `PreferCoverName=0` かつ `SortOrder=archive` の場合は、最初の有効画像を見つけた時点で走査を打ち切ります。
- **画像デコード**:
  - JPEG: 静的リンクした `libjpeg-turbo` でボトムアップ 24bit DIB へ直接展開（`GetPreview` 時は DCT 縮小を使用）
  - その他の画像形式: Windows 標準の WIC（透過画像は白背景に合成）
  - WIC で開けない形式（WebP / AVIF / HEIC / JXL 等）: 設定（`FallbackOrder`）に応じて、同じフォルダの他の Susie `00IN` 画像プラグイン（64bit: `*.sph`、32bit: `*.spi`）および任意の ImageMagick（標準入出力パイプ経由・一時ファイルなし・既定 OFF）を代替処理として利用できます。
- **サムネイル形式バッジ（任意）**:
  - `OverlayBadge=1` にすると、画像の右下に `PDF` / `EPUB` / `AZW3` / `ZIP` / `RAR` 等の形式バッジを描画します（`OverlayBadge=2` にすると `GetPreview` 呼び出し時のみ描画します）。
- **メモリキャッシュ**:
  - 書庫から取り出した表紙データを最大 16 件（合計 32MB まで）メモリに保持します。
  - PDF は 1 ページ目のサイズ情報を最大 32 件、`GetPreview` 描画結果を最大 16 件（合計 16MB まで）メモリに保持します（ファイルハンドルは保持しません）。
  - `GetPreview` 時の PDF 描画では注釈（`FPDF_ANNOT`）を省き、`GetPicture` 時のみ描画します。

## 導入方法

1. 使用するファイラーやビューアのビット数に合わせて `ifcover.sph`（64bit）または `ifcover.spi`（32bit）を Susie プラグインフォルダへ配置します。
2. 必要な外部 DLL（プラグインと同じビット数のもの）を同じフォルダ、1つ上のフォルダ、または `PATH` 上に配置します。

### 外部 DLL・ツール一覧

| DLL / ツール | 用途 | 必須/任意 | 入手先・備考 |
|---|---|---|---|
| `pdfium.dll` | PDF / AI 表示 | PDF / AI を使う場合 | [pdfium-binaries](https://github.com/bblanchon/pdfium-binaries/releases)（64bit `.sph` には `win-x64`、32bit `.spi` には `win-x86`） |
| `7z.dll` | 7z / RAR / TAR / LZH 等の書庫表示 | 7z 等の書庫を使う場合 | [7-Zip](https://www.7-zip.org/) 同梱の 64bit版 / 32bit版（通常の ZIP / CBZ / EPUB / Office は未配置でも動作） |
| `UnRAR64.dll` / `UnRAR.dll` | RAR / CBR の高速展開 | 任意 | [RARLAB (UnRAR DLL)](https://www.rarlab.com/rar_add.htm)（配置すると先頭画像のみ即展開。未配置時は `7z.dll` を使用） |
| その他の Susie `00IN` プラグイン | WIC 非対応画像の補助 | 任意 | 同じフォルダの `*.sph` / `*.spi` を自動検出（WebP / AVIF / HEIC / JXL 等） |
| ImageMagick（`magick.exe` 等） | WIC 非対応画像の代替展開 | 任意（既定 OFF） | [ImageMagick](https://imagemagick.org/script/download.php)（`UseImageMagick=1` 時にパイプ経由で呼び出し。パス・引数は `ifcover.ini` で変更可能） |

ZIP / CBZ / EPUB / Office / AZW3 / MOBI / AZW / PRC / FB2 / DWG / DXF / PSD / PSB / BLEND / カメラ RAW プレビュー / 音声・動画カバーアートは外部 DLL なしで動作します。`pdfium.dll` と `7z.dll` は片方だけ配置しても、配置した側の形式は動作します。

## 設定

ホストソフトのプラグイン設定画面（`ConfigurationDlg`）から設定ダイアログを開けるほか、プラグインと同じフォルダの `ifcover.ini` を直接編集できます。ファイルがない場合は既定値で動作します。

```ini
[ifcover]
MaxPictureSize=1600
MaxPreviewSize=512
PdfDpi=150
SortOrder=natural
PreferCoverName=1
RarFastFirstImage=1
OverlayBadge=0
FallbackOrder=susie
SusiePriority=
SusieExclude=
SusieExtRules=
UseImageMagick=0
ImageMagickExe=magick.exe
ImageMagickArgs={in} {resize} -background white -alpha remove -alpha off -depth 8 bmp3:-
ImageMagickTimeoutMs=10000
PreviewOnlyExts=
```

| キー | 既定値 | 範囲・値 | 内容 |
|---|---:|---|---|
| `MaxPictureSize` | `1600` | `64`〜`8192` | `GetPicture` 時の PDF 最大辺（ピクセル） |
| `MaxPreviewSize` | `512` | `0`〜`4096` | `GetPreview` 時の最大辺（ピクセル）。`0` で書庫内画像の縮小を無効化 |
| `PdfDpi` | `150` | `36`〜`600` | `GetPicture` 時の PDF 基準解像度（DPI）。`MaxPictureSize` を超える場合は縮小 |
| `SortOrder` | `natural` | `natural` / `name` / `archive` | 書庫内画像の並び順（数値順 / 文字順 / 格納順） |
| `PreferCoverName` | `1` | `0` / `1` | `1`: `cover` / `folder` / `front` / `表紙` 等のファイル名を優先 |
| `RarFastFirstImage` | `1` | `0` / `1` | `1`: `UnRAR64.dll` / `UnRAR.dll` で先頭画像を高速展開、`0`: `7z.dll` で全件走査 |
| `OverlayBadge` | `0` | `0` / `1` / `2` | `0`: 無効、`1`: 画像の右下に形式バッジを表示、`2`: `GetPreview` 時のみ表示 |
| `FallbackOrder` | `susie` | `susie` / `magick` / `magick_only` / `none` | WIC 失敗時の代替順（`susie`: Susie→ImageMagick、`magick`: ImageMagick→Susie、`magick_only`: ImageMagick のみ、`none`: 代替なし） |
| `SusiePriority` | 空欄 | `,` または `;` 区切りのプラグイン名 | 代替処理で優先して使う Susie プラグインの順序（設定画面「プラグイン管理」で並び替え可） |
| `SusieExclude` | 空欄 | `;` 区切りのプラグイン名 | 自動探索から除外する Susie プラグイン名（設定画面「プラグイン管理」のチェックボックスで切替可） |
| `SusieExtRules` | 空欄 | `\|` 区切りの `プラグイン名=拡張子` | プラグインごとの対象拡張子指定（例: `ifwebp.sph=*.webp;*.avif\|ifjxl.sph=*.jxl`、設定画面「プラグイン管理」で設定可） |
| `UseImageMagick` | `0` | `0` / `1` | `1`: WIC 失敗時の代替として ImageMagick を有効化 |
| `ImageMagickExe` | `magick.exe` | ファイル名またはパス | 実行ファイル名のみ指定時はプラグイン同フォルダ → `tools\` → 親フォルダ → `PATH` から自動検出。パス指定も可 |
| `ImageMagickArgs` | 上記参照 | コマンドライン雛形 | `{in}`（`webp:-[0]` 等の入力指定）、`{ext}`（拡張子）、`{resize}`（`GetPreview` 時の縮小指定）、`{max}`（最大辺数値）を展開 |
| `ImageMagickTimeoutMs` | `10000` | `500`〜`120000` | 外部プロセスのタイムアウト時間（ミリ秒） |
| `PreviewOnlyExts` | 空欄 | `;` 区切りの拡張子または `*` | `GetPreview`（サムネイル）のみ応答し、`GetPicture`（通常表示）は非対応を返して他プラグイン／デコーダへ流す拡張子（例: `psd;psb;mp4;mkv`、`*` で全形式） |

## ビルド方法

Linux（Ubuntu / Debian 等）上の MinGW-w64 クロスコンパイラで 64bit / 32bit 両方をビルドできます。

### 必要なツール

- `gcc-mingw-w64-x86-64`
- `gcc-mingw-w64-i686`
- `curl`, `7z`（`make deps` で `libjpeg-turbo` の静的ライブラリを取得する場合）

### 手順

```sh
make deps
make all
```

ビルド完了後、以下に生成されます。

- `build/ifcover.sph`（64bit）
- `build/ifcover.spi`（32bit）

## ライセンス

本ソフトウェアのソースコードは [MIT License](LICENSE) の下で公開されています。

ビルド済みバイナリには `libjpeg-turbo` が静的リンクされています。サードパーティライセンスの詳細は [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md) を参照してください。
