package org.umediaplus.exo;

import androidx.annotation.OptIn;
import androidx.media3.common.ParserException;
import androidx.media3.common.util.UnstableApi;
import androidx.media3.extractor.mkv.MatroskaExtractor;
import androidx.media3.extractor.text.SubtitleParser;

/**
 * Media3's Matroska extractor with one change: a track WITHOUT a Language element gets "und"
 * instead of the spec default "eng".
 *
 * Why: track names are part of the watch-history key and of the per-show dub preference
 * (player-contract §7), and they must come out exactly as libVLC 3 named them. VLC treats a missing
 * language as "no language": the Бункер releases (titles RUS / ENG, no language elements) are stored
 * in the history as "RUS" and "ENG". Media3 would call both tracks English, and the namer would
 * produce "RUS - [English]" - a different key, and the saved dub preference would silently stop
 * matching. The LanguageIETF (BCP 47) element, which Media3 ignores, is used when it is the only
 * language given.
 */
@OptIn(markerClass = UnstableApi.class)
final class UmpMatroskaExtractor extends MatroskaExtractor {

    private static final int ID_TRACK_ENTRY = 0xAE;
    private static final int ID_LANGUAGE = 0x22B59C;
    private static final int ID_LANGUAGE_IETF = 0x22B59D;
    private static final int ELEMENT_TYPE_STRING = 3; // EbmlProcessor.ELEMENT_TYPE_STRING

    private boolean languageSeen;
    private String ietfLanguage;

    UmpMatroskaExtractor(SubtitleParser.Factory subtitleParserFactory, int flags) {
        super(subtitleParserFactory, flags);
    }

    @Override
    protected int getElementType(int id) {
        if (id == ID_LANGUAGE_IETF) {
            return ELEMENT_TYPE_STRING;
        }
        return super.getElementType(id);
    }

    @Override
    protected void startMasterElement(int id, long contentPosition, long contentSize)
            throws ParserException {
        if (id == ID_TRACK_ENTRY) {
            languageSeen = false;
            ietfLanguage = null;
        }
        super.startMasterElement(id, contentPosition, contentSize);
    }

    @Override
    protected void stringElement(int id, String value) throws ParserException {
        if (id == ID_LANGUAGE_IETF) {
            ietfLanguage = value;
            return;
        }
        if (id == ID_LANGUAGE) {
            languageSeen = true;
        }
        super.stringElement(id, value);
    }

    @Override
    protected void endMasterElement(int id) throws ParserException {
        if (id == ID_TRACK_ENTRY && !languageSeen) {
            super.stringElement(ID_LANGUAGE,
                    ietfLanguage != null && !ietfLanguage.isEmpty() ? ietfLanguage : "und");
        }
        super.endMasterElement(id);
    }
}
