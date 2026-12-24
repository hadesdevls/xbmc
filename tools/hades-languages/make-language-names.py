#!/usr/bin/env python3
"""make-language-names.py <system/language-names>: what each language of the interface calls the languages of a film.

The names are those of Unicode's CLDR, read with ICU 79 (libicui18n.so.79, CLDR 49; built from the sources of its
release 79.1, with its folder in LD_LIBRARY_PATH), each as it begins a text. One file for each language that the interface can have but English, whose names Kodi has already: <language
add-on>.txt, with a line for each language, its BCP 47 tag, a tab and its name. The names that CLDR lacks in a language
are left out: Kodi's English name stands then.

It is run by hand when ICU brings names that are wanted; what it writes is kept in the tree, and a build does not run it.
"""
import ctypes
import pathlib
import sys

ICU = "79"
i18n = ctypes.CDLL(f"libicui18n.so.{ICU}")
uc = ctypes.CDLL(f"libicuuc.so.{ICU}")
HERE = pathlib.Path(__file__).resolve().parent

# the languages of ISO 639 that films, their subtitles and the files of both name: all of ISO 639-1, and those of 639-2
# and 639-3 that CLDR names in English
ONE = """aa ab ae af ak am an ar as av ay az ba be bg bi bm bn bo br bs ca ce ch co cr cs cu cv cy da de dv dz ee el en eo
es et eu fa ff fi fj fo fr fy ga gd gl gn gu gv ha he hi ho hr ht hu hy hz ia id ie ig ii ik io is it iu ja jv ka kg ki kj
kk kl km kn ko kr ks ku kv kw ky la lb lg li ln lo lt lu lv mg mh mi mk ml mn mr ms mt my na nb nd ne ng nl nn no nr nv ny
oc oj om or os pa pi pl ps pt qu rm rn ro ru rw sa sc sd se sg si sk sl sm sn so sq sr ss st su sv sw ta te tg th ti tk tl
tn to tr ts tt tw ty ug uk ur uz ve vi vo wa wo xh yi yo za zh zu""".split()
MORE = """ace akk ang ann apc arc arn arp ars arz ast awa ban bar bas bem ber bho bik bin bla brx bua bug ceb chr chy ckb
cop crs csb dak dar den doi dsb dua dum dyu egy enm ewo fil fon frm fro frr fur gaa gan gez gil goh got grb grc gsw gwi hak
haw hil hit hmn hsb hsn iba ilo inh jbo jpr jrb kab kac kaw kbd kea kha khk kok kos kpe krc krl kru ksh kum kut lad lez lij
lmo lou lus lzh mad mag mai mak man mas mdf men mga mic min mnc mni moh mos mul mus mwl myv nan nap nds new nia niu non nqo
nso nwc nym osa ota pag pal pam pap pau pcm peo phn pms pon prg pro raj rap rar rom rup sad sah sam sas sat scn sco sga shn
sid sma smj smn sms snk sog srn srr suk sus sux swb syc syr szl tem ter tet tig tiv tkl tlh tli tmh tog tpi tsi tum tvl tyv
udm uga umb und vai vec vep vot wal war was wuu xal yap yue zap zen zgh zun zxx zza""".split()
# ... and the varieties that a track says
KINDS = """en-US en-GB en-AU en-CA en-IE en-IN en-NZ en-ZA en-SG en-HK es-ES es-MX es-419 es-AR es-BO es-CL es-CO es-CR
es-CU es-DO es-EC es-GT es-HN es-NI es-PA es-PE es-PR es-PY es-SV es-US es-UY es-VE fr-FR fr-CA fr-BE fr-CH de-DE de-AT
de-CH pt-PT pt-BR it-IT it-CH nl-NL nl-BE ca-ES ca-valencia zh-CN zh-TW zh-HK zh-SG zh-Hans zh-Hant zh-Hans-CN zh-Hant-TW
zh-Hant-HK yue-HK yue-Hant yue-Hans cmn cmn-Hans cmn-Hant ar-EG ar-SA ar-AE ar-MA ar-LB ar-SY ar-001 fa-AF fa-IR sr-Latn
sr-Cyrl sr-RS bs-BA hr-HR sl-SI mk-MK bg-BG cs-CZ sk-SK pl-PL hu-HU ro-RO ro-MD ru-RU uk-UA be-BY et-EE lv-LV lt-LT da-DK
sv-SE sv-FI nb-NO nn-NO no-NO fi-FI is-IS el-GR tr-TR he-IL hi-IN bn-BD bn-IN gu-IN kn-IN ml-IN mr-IN pa-IN ta-IN ta-LK
te-IN ur-PK ur-IN ja-JP ko-KR th-TH vi-VN id-ID ms-MY fil-PH gl-ES eu-ES""".split()

DIALECTS, BEGINS_A_TEXT, OR_NOTHING = 1, (1 << 8) + 2, (3 << 8) + 1


class Names:
    def __init__(self, locale):
        self.error = ctypes.c_int(0)
        kinds = (ctypes.c_int * 3)(DIALECTS, BEGINS_A_TEXT, OR_NOTHING)
        opened = getattr(i18n, f"uldn_openForContext_{ICU}")
        opened.restype = ctypes.c_void_p
        self.at = ctypes.c_void_p(opened(locale.encode(), kinds, 3, ctypes.byref(self.error)))
        assert self.error.value <= 0 and self.at, locale

    def of(self, tag):
        wide = (ctypes.c_uint16 * 200)()
        self.error.value = 0
        # (und is the empty locale for the one and a language like the others for the other)
        kind = "language" if tag == "und" else "locale"
        size = getattr(i18n, f"uldn_{kind}DisplayName_{ICU}")(self.at, tag.replace("-", "_").encode(), wide, 200,
                                                              ctypes.byref(self.error))
        if self.error.value > 0 or size <= 0:
            return ""
        return bytes(wide)[:2 * size].decode("utf-16-le")


def locale_of(add_on):
    special = {"sr_rs@latin": "sr_Latn_RS", "sr_rs": "sr_Cyrl_RS", "zh_cn": "zh_Hans_CN", "zh_tw": "zh_Hant_TW",
               "nb_no": "nb_NO", "uz_uz": "uz_Latn_UZ", "bs_ba": "bs_Latn_BA", "az_az": "az_Latn_AZ"}
    return special.get(add_on, add_on)


def main(folder):
    folder.mkdir(exist_ok=True)
    overlay = HERE.parents[1] / "system/language-overlay"
    adds = sorted(p.name for p in overlay.iterdir() if p.is_dir())
    tags = sorted(dict.fromkeys(ONE + MORE + KINDS), key=str.lower)
    for add_on in adds:
        names, rows = Names(locale_of(add_on.removeprefix("resource.language."))), []
        for tag in tags:
            name = names.of(tag)
            # (what is not known stands as its own code)
            if name and name.lower() not in (tag.lower(), tag.lower().replace("-", "_")) and "\n" not in name:
                rows.append(f"{tag}\t{name}\n")
        old = folder / f"{add_on}.txt"
        if len(rows) < 40:
            old.unlink(missing_ok=True)
            print(f"{add_on}: {len(rows)} names, left out")
            continue
        old.write_text("".join(rows), encoding="utf-8")
        print(f"{add_on}: {len(rows)}")


if __name__ == "__main__":
    main(pathlib.Path(sys.argv[1]))
