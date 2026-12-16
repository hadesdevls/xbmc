The translations that come with this build, for the strings of Kodi that a language add-on leaves untranslated

Kodi takes the translations of its core strings from a language add-on of its repository
(resource.language.xx_yy), and many of those are not complete. A file here fills what the add-on
leaves untranslated, never what it translates:

  <language add-on id>/strings.po       the core strings
  <language add-on id>/<add-on id>.po   the strings of that add-on (skin.estuary.po, for one)

Each entry has the numeric id of its string (msgctxt "#nnnnn"), the English text it was made from
(msgid) and the translation (msgstr), and ends with an empty line, as in strings.po. When the
language is loaded (CLocalizeStrings), an entry is used only where the add-on has no translation
made from the English text of this build, and only while its msgid is that English text, byte for
byte: the translation of a text whose English has changed since is left out, and the English text
is shown. English (resource.language.en_gb) takes nothing from here.
