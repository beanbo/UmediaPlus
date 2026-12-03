package org.umediaplus.exo;

import android.net.Uri;
import androidx.annotation.OptIn;
import androidx.media3.common.util.UnstableApi;
import androidx.media3.extractor.DefaultExtractorsFactory;
import androidx.media3.extractor.Extractor;
import androidx.media3.extractor.ExtractorsFactory;
import androidx.media3.extractor.avi.AviExtractor;
import androidx.media3.extractor.mkv.MatroskaExtractor;
import androidx.media3.extractor.text.DefaultSubtitleParserFactory;
import androidx.media3.extractor.text.SubtitleParser;
import java.util.List;
import java.util.Map;
import org.umediaplus.avi.AviStats;
import org.umediaplus.avi.UmpAviExtractor;

/**
 * DefaultExtractorsFactory with two replacements: our AVI extractor instead of Media3's (see
 * org.umediaplus.avi), and the Matroska extractor that keeps "no language" as "und" (see
 * UmpMatroskaExtractor). Everything else - the sniffing order by file extension / content type,
 * subtitle transcoding during extraction, all other containers - is Media3's, untouched; the
 * settings DefaultMediaSourceFactory pushes into the factory are forwarded and mirrored so the
 * replacement Matroska extractor is built with the same flags Media3 would have used.
 */
@OptIn(markerClass = UnstableApi.class)
public final class UmpExtractorsFactory implements ExtractorsFactory {

    private final DefaultExtractorsFactory delegate = new DefaultExtractorsFactory();
    private final AviStats aviStats;
    private SubtitleParser.Factory subtitleParserFactory = new DefaultSubtitleParserFactory();
    private boolean textTrackTranscodingEnabled = true;
    private boolean parseHagcMetadata = true;

    public UmpExtractorsFactory(AviStats aviStats) {
        this.aviStats = aviStats;
    }

    @SuppressWarnings("deprecation") // Still called by DefaultMediaSourceFactory in 1.11.
    @Deprecated
    @Override
    public synchronized ExtractorsFactory experimentalSetTextTrackTranscodingEnabled(boolean enabled) {
        delegate.experimentalSetTextTrackTranscodingEnabled(enabled);
        textTrackTranscodingEnabled = enabled;
        return this;
    }

    @Override
    public synchronized ExtractorsFactory setSubtitleParserFactory(SubtitleParser.Factory factory) {
        delegate.setSubtitleParserFactory(factory);
        subtitleParserFactory = factory;
        return this;
    }

    @Override
    public synchronized ExtractorsFactory experimentalSetCodecsToParseWithinGopSampleDependencies(
            int codecFlags) {
        delegate.experimentalSetCodecsToParseWithinGopSampleDependencies(codecFlags);
        return this;
    }

    @Override
    public synchronized ExtractorsFactory setParseHagcMetadata(boolean parse) {
        delegate.setParseHagcMetadata(parse);
        parseHagcMetadata = parse;
        return this;
    }

    @Override
    public synchronized Extractor[] createExtractors() {
        return replace(delegate.createExtractors());
    }

    @Override
    public synchronized Extractor[] createExtractors(Uri uri, Map<String, List<String>> headers) {
        return replace(delegate.createExtractors(uri, headers));
    }

    private Extractor[] replace(Extractor[] extractors) {
        for (int i = 0; i < extractors.length; i++) {
            Extractor e = extractors[i];
            if (e instanceof AviExtractor) {
                extractors[i] = new UmpAviExtractor(aviStats);
            } else if (e != null && e.getClass() == MatroskaExtractor.class) {
                // Same flags DefaultExtractorsFactory computes (Media3 1.11.1).
                int flags = (textTrackTranscodingEnabled ? 0 : MatroskaExtractor.FLAG_EMIT_RAW_SUBTITLE_DATA)
                        | (parseHagcMetadata ? 0 : MatroskaExtractor.FLAG_DISABLE_HAGC_METADATA);
                extractors[i] = new UmpMatroskaExtractor(subtitleParserFactory, flags);
            }
        }
        return extractors;
    }
}
