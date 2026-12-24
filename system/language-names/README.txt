What each language of the interface calls the languages of a film, its sound and its subtitles

Kodi knows the languages by their English names. With the interface in another language, a file here says how that
language calls them (CLocalizeStrings::GetLanguageName()):

  <language add-on id>.txt   a line for each language: its BCP 47 tag, a tab, and its name

A language without a file, or a name that its file does not have, keeps the English one of Kodi. What a user names in
<languagecodes> of advancedsettings.xml goes before any of them.

The names are those of the Common Locale Data Repository (CLDR) of Unicode, version 49, read from ICU 79 by
tools/hades-languages/make-language-names.py. Do not edit them: change the script and run it again.

Copyright (C) 2001-2026 Unicode, Inc. They are under the Unicode License v3 (LICENSE.txt).
