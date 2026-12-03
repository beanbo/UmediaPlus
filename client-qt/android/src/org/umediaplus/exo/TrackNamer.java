package org.umediaplus.exo;

import androidx.annotation.Nullable;
import java.util.Locale;

/**
 * Track names exactly as libVLC 3 builds them (src/input/es_out.c), because the watch history and
 * the per-show dub / subtitle preferences are keyed by these strings (player-contract §7; real
 * history rows: "Track 1", "Track 2", "RUS", "ENG", "Rus - [Russian]", "Eng - [English]"):
 *
 *   "<title> - [<Language>]"  |  "<title>"  |  "Track N - [<Language>]"  |  "Track N"
 *
 * N is the 1-based index of the track within its type in container order; Language is the English
 * name of the ISO 639 code; "und" / empty count as no language; "Track" is never localised.
 */
public final class TrackNamer {

    private TrackNamer() {}

    public static String name(@Nullable String label, @Nullable String language, int indexInType) {
        String lang = languageName(language);
        String title = label == null ? "" : label.trim();
        if (!title.isEmpty()) {
            return lang == null ? title : title + " - [" + lang + "]";
        }
        String base = "Track " + indexInType;
        return lang == null ? base : base + " - [" + lang + "]";
    }

    /** English display name of an ISO 639-1/-2 (or BCP 47) code; null for none/undetermined. */
    @Nullable
    public static String languageName(@Nullable String code) {
        if (code == null) return null;
        String c = code.trim();
        if (c.isEmpty()) return null;
        // A separator-only tag ("-", seen in badly muxed .mkv) splits into NO parts: indexing [0]
        // threw on the exo thread, which killed the app every time that file was opened.
        String[] parts = c.split("[-_]");
        String primary = parts.length == 0 ? "" : parts[0].toLowerCase(Locale.ROOT);
        if (primary.isEmpty() || primary.equals("und") || primary.equals("mul")
                || primary.equals("zxx") || primary.equals("mis")) {
            return null;
        }
        // Media3 normalises 3-letter codes to 2 letters where one exists; the rest (and the
        // bibliographic variants VLC also knows) go through this small map first.
        switch (primary) {
            case "rus": return "Russian";
            case "eng": return "English";
            case "ukr": return "Ukrainian";
            case "ger": case "deu": return "German";
            case "fre": case "fra": return "French";
            case "spa": return "Spanish";
            case "ita": return "Italian";
            case "jpn": return "Japanese";
            case "chi": case "zho": return "Chinese";
            case "kor": return "Korean";
            case "pol": return "Polish";
            case "cze": case "ces": return "Czech";
            default: break;
        }
        String name = Locale.forLanguageTag(primary).getDisplayLanguage(Locale.ENGLISH);
        if (name == null || name.isEmpty() || name.equalsIgnoreCase(primary)) {
            return c; // Unknown code: VLC shows the code itself.
        }
        return name;
    }
}
