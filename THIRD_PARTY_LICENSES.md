# Third-Party Licenses

`ifcover` のビルド済みバイナリ（`ifcover.sph` / `ifcover.spi`）には、以下のライブラリが静的リンクされています。

## libjpeg-turbo

- バージョン: 3.2.2
- プロジェクト: https://libjpeg-turbo.org/
- ライセンス: IJG License / Modified (3-clause) BSD License / zlib License
- 原文:
  - [third_party/libjpeg-turbo/LICENSE.md](third_party/libjpeg-turbo/LICENSE.md)
  - [third_party/libjpeg-turbo/README.ijg](third_party/libjpeg-turbo/README.ijg)

This software is based in part on the work of the Independent JPEG Group.

---

## 実行時に動的読み込みする外部 DLL（本リポジトリおよびバイナリには含まれません）

以下は利用者が別途配置した場合にのみ実行時に `LoadLibrary` で読み込む外部モジュールです。本ソフトウェアにコードやバイナリは含まれていません。

- `pdfium.dll`（PDFium）
- `7z.dll`（7-Zip）
- `UnRAR64.dll` / `UnRAR.dll`（RARLAB UnRAR）
- 同フォルダ内の他の Susie `00IN` 画像プラグイン（`*.sph` / `*.spi`）
