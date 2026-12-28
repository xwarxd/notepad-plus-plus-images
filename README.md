<p align="center">
  <img src="docs-images/icon.png" alt="Notepad with a picture in it" width="110">
</p>

# Notepad++ with images

A changed version of [Notepad++](https://github.com/notepad-plus-plus/notepad-plus-plus) that lets you paste pictures into your text files and see them while you type.

It is handy for notes, guides and to-do lists where a screenshot says more than words. Copy a picture, press Ctrl+V, and it appears between your lines. Everything else works like the Notepad++ you know, and your files stay normal text files.

![A picture shown inside a text file](docs-images/inline-image.png)

## What this version adds

- **Paste a picture** with Ctrl+V. It appears right below your text.
- **Copy it back** in full size. Click the picture, then press Ctrl+C.
- **Large pictures are shown smaller**, so they never fill the window. You can change the limit in **Settings > Preferences > Editing 2**.
- **Your file stays a normal text file.** The picture is saved as a PNG in a folder next to it, and one short line in the text points to it.

If you open the file in another editor, you will see that short line instead of the picture. When you move the text file, move its picture folder too.

## Install

Get the files from the [latest release](https://github.com/xwarxd/notepad-plus-plus-images/releases/latest). They are for 64-bit Windows.

- **Setup:** adds this version to the Notepad++ you already have. Your settings and plugins stay as they are. Run the setup again if you want the original back.
- **Portable ZIP:** unzip it anywhere and open `notepad++.exe`. Nothing is installed.

Windows may warn you that the publisher is unknown, because these files are not signed.

## Ideas and requests

Would you like a new feature, or did something not work? Feel free to [tell me here](https://github.com/xwarxd/notepad-plus-plus-images/issues/new). You do not need to be technical, just describe what you would like. All ideas are welcome, big or small, and I reply quickly.

## Credits

Notepad++ is made by Don Ho and its contributors, and nearly all of this code is theirs. This is an unofficial version, so please report problems with it [here](https://github.com/xwarxd/notepad-plus-plus-images/issues) and not to the Notepad++ team.

Licence: [GPL 3.0](LICENSE), the same as Notepad++. The original README follows.

---

What is Notepad++ ?
===================

[![GitHub release](https://img.shields.io/github/release/notepad-plus-plus/notepad-plus-plus.svg)](../../releases/latest)&nbsp;&nbsp;&nbsp;&nbsp;[![Build Status](https://img.shields.io/github/actions/workflow/status/notepad-plus-plus/notepad-plus-plus/CI_build.yml)](https://github.com/notepad-plus-plus/notepad-plus-plus/actions/workflows/CI_build.yml)
&nbsp;&nbsp;&nbsp;&nbsp;[![Join the discussions at https://community.notepad-plus-plus.org/](https://notepad-plus-plus.org/assets/images/NppCommunityBadge.svg)](https://community.notepad-plus-plus.org/)

Notepad++ is a free (free as in both "free speech" and "free beer") source code
editor and Notepad replacement that supports several programming languages and
natural languages. Running in the MS Windows environment, its use is governed by
[GPL License](LICENSE).

See the [Notepad++ official site](https://notepad-plus-plus.org/) for more information.


Notepad++ GPG Release Key
-------------------------
_Since the release of version 7.6.5 Notepad++ is signed using GPG with the following key:_

- **Signer:** Notepad++
- **E-mail:** don.h@free.fr
- **Key ID:** 0x8D84F46E
- **Key fingerprint:** 14BC E436 2749 B2B5 1F8C 7122 6C42 9F1D 8D84 F46E
- **Key type:** RSA 4096/4096
- **Created:** 2019-03-11
- **Expires:** 2027-03-13

https://github.com/notepad-plus-plus/notepad-plus-plus/blob/master/nppGpgPub.asc


Supported OS
------------

All the Windows systems still supported by Microsoft are supported by Notepad++. However, not all Notepad++ users can or want to use the newest system. Here is the [Supported systems information](SUPPORTED_SYSTEM.md) you may need in case you are one of them.




Build Notepad++
---------------

Please follow [build guide](BUILD.md) to build Notepad++ from source.


Contribution
------------

Contributions are welcome. Be mindful of our [Contribution Rules](CONTRIBUTING.md) to increase the likelihood of your contribution getting accepted.

[Notepad++ Contributors](https://github.com/notepad-plus-plus/notepad-plus-plus/graphs/contributors)

