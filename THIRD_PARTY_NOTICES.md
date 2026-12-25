# Third-party software

taw is licensed under the GNU Affero General Public License v3 (see [LICENSE](LICENSE)). It is
built with the following, each under its own licence.

| Component | Used for | Licence | Shipped in |
| --- | --- | --- | --- |
| [JUCE](https://juce.com) 9 | audio, plugins, windows, file formats | AGPLv3 (JUCE's open-source option) | every build |
| [VST3 SDK](https://github.com/steinbergmedia/vst3sdk) (through JUCE) | hosting VST3 plugins | MIT | every build |
| [Steinberg ASIO SDK](https://www.steinberg.net/developers/) 2.3.4 | ASIO audio devices | GPLv3 (the SDK's open-source option) | Windows |
| [FFmpeg](https://ffmpeg.org) 9.0.2, [Gyan Doshi's shared "full" build](https://github.com/GyanD/codexffmpeg) | video (decoding, `bv` encoding) | GPLv3 (this build enables GPL components) | Windows, as DLLs next to taw.exe |
| [QR Code generator](https://github.com/nayuki/QR-Code-generator) 1.8.0, by Project Nayuki | the phone link's address as a QR code | MIT | every build |
| [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) 3.6.5 | the phone link over HTTPS | Apache-2.0 | every build |
| [Signalsmith DSP](https://github.com/Signalsmith-Audio/dsp), by Signalsmith Audio / Geraint Luff | taw Limiter's gain smoothing; taw Reverb's delays and mixing | MIT | every build, in the stock plugins |
| [Signalsmith Basics](https://github.com/Signalsmith-Audio/basics), by Signalsmith Audio / Geraint Luff | taw Reverb's structure is adapted from its `reverb.h` (notice in `plugins/reverb/Dsp.h`) | MIT | every build, in the stock plugins |
| [AKWF-FREE](https://github.com/KristofferKarlAxelEkstrand/AKWF-FREE), by Kristoffer Ekstrand | six of taw Grain's wavetables, reduced to their harmonics' levels (files listed in `plugins/grain/tools/waves.txt`) | CC0 1.0 | every build, in the stock plugins |

JUCE itself contains third-party code (FLAC, Ogg Vorbis, zlib, libpng, libjpeg and others),
listed with their licences in JUCE's `LICENSE.md` and in the source files under
`modules/` of the JUCE release taw builds against.

## FFmpeg

The Windows download includes FFmpeg's DLLs (`avformat`, `avcodec`, `avutil`, `swscale`,
`swresample`), unmodified from Gyan Doshi's build, with FFmpeg's licence (`FFMPEG-LICENSE.txt`)
and the build's README (`FFMPEG-README.txt`, which lists the external libraries it was built
with and their versions). Each GitHub release attaches FFmpeg's source for that version
(`ffmpeg-<version>-source.tar.*`). The sources of the external libraries are linked from the
build's README and from <https://www.gyan.dev/ffmpeg/builds/>.

On macOS taw doesn't ship FFmpeg: it uses the one you install (`brew install ffmpeg`), if any.

## Signalsmith DSP and Basics

Both are MIT-licensed. DSP's notice (Basics' is the same licence, "Copyright 2022-2025 Signalsmith
Audio / Geraint Luff"):

> Copyright (c) 2021 Geraint Luff / Signalsmith Audio Ltd.
>
> Permission is hereby granted, free of charge, to any person obtaining a copy
> of this software and associated documentation files (the "Software"), to deal
> in the Software without restriction, including without limitation the rights
> to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
> copies of the Software, and to permit persons to whom the Software is
> furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all
> copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
> IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
> FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
> AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
> LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
> OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
> SOFTWARE.

## Trademarks

VST and ASIO are trademarks of Steinberg Media Technologies GmbH. taw is not affiliated with or
endorsed by Steinberg.
