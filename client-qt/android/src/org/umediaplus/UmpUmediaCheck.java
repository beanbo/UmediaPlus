package org.umediaplus;

import android.app.Activity;
import android.app.Dialog;
import android.graphics.Color;
import android.net.Uri;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

/** The provider's own visible page. Only the user's choice returns to the player. */
final class UmpUmediaCheck {
    static final String PLAYLIST = "https://umedia.click/tv.xml";
    interface Result { void closed(String request, String choice); }

    private final Activity host;
    private final Result result;
    private Dialog dialog;
    private WebView page;
    private String request;

    UmpUmediaCheck(Activity host, Result result) {
        this.host = host;
        this.result = result;
    }

    static boolean providerOrigin(Uri url) {
        return "https".equalsIgnoreCase(url.getScheme()) && "umedia.click".equalsIgnoreCase(url.getHost())
            && url.getUserInfo() == null && (url.getPort() == -1 || url.getPort() == 443);
    }

    void show(String id) {  // Android UI thread
        if (request != null || host.isFinishing() || host.isDestroyed()) {
            result.closed(id, "unavailable");
            return;
        }
        request = id;
        try {
            final Dialog window = new Dialog(host, android.R.style.Theme_Material_NoActionBar_Fullscreen);
            dialog = window;
            final WebView web = new WebView(host);
            page = web;
            web.setId(View.generateViewId());
            WebSettings settings = web.getSettings();
            settings.setJavaScriptEnabled(true);
            settings.setDomStorageEnabled(true);
            settings.setAllowFileAccess(false);
            settings.setAllowContentAccess(false);
            settings.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);

            LinearLayout panel = new LinearLayout(host);
            panel.setOrientation(LinearLayout.VERTICAL);
            LinearLayout tools = new LinearLayout(host);
            tools.setGravity(Gravity.CENTER_VERTICAL);
            int margin = Math.round(12 * host.getResources().getDisplayMetrics().density);
            tools.setPadding(margin, 0, margin, 0);
            tools.setBackgroundColor(Color.rgb(21, 25, 32));
            TextView title = new TextView(host);
            title.setText("Проверка Umedia · umedia.click");
            title.setTextSize(20);
            title.setTextColor(Color.WHITE);
            tools.addView(title, new LinearLayout.LayoutParams(0, -2, 1));
            Button done = new Button(host);
            done.setId(View.generateViewId());
            done.setText("Готово, продолжить");
            done.setOnClickListener(v -> finish("retry"));
            tools.addView(done);
            Button cancel = new Button(host);
            cancel.setText("Отмена");
            cancel.setOnClickListener(v -> finish("cancel"));
            tools.addView(cancel);
            panel.addView(tools, -1, -2);
            panel.addView(web, new LinearLayout.LayoutParams(-1, 0, 1));
            done.setNextFocusDownId(web.getId());
            cancel.setNextFocusDownId(web.getId());
            web.setNextFocusUpId(done.getId());

            web.setWebViewClient(new WebViewClient() {
                @Override public boolean shouldOverrideUrlLoading(WebView w, WebResourceRequest r) {
                    if (!r.isForMainFrame()) return false;
                    if (providerOrigin(r.getUrl())) return false;
                    title.setText("Переход за пределы umedia.click");
                    return true;
                }
                @Override public void onPageStarted(WebView w, String url, android.graphics.Bitmap icon) {
                    if (page == w && !providerOrigin(Uri.parse(url))) finish("unavailable");
                }
                @Override public void onReceivedError(WebView w, WebResourceRequest r, WebResourceError error) {
                    if (page == w && r.isForMainFrame()) title.setText("Страница umedia.click недоступна");
                }
                @Override public boolean onRenderProcessGone(WebView w, RenderProcessGoneDetail detail) {
                    if (page == w) finish("unavailable");
                    return true;
                }
            });
            window.setContentView(panel);
            window.getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            window.setOnDismissListener(d -> { if (dialog == window) finish("cancel"); });
            window.setOnKeyListener((d, key, event) -> {
                if (!web.hasFocus() || (key != KeyEvent.KEYCODE_MENU
                        && (key != KeyEvent.KEYCODE_DPAD_UP || web.canScrollVertically(-1)))) return false;
                if (event.getAction() == KeyEvent.ACTION_DOWN) done.requestFocus();
                return true;
            });
            window.show();
            done.requestFocus();
            web.loadUrl(PLAYLIST);
        } catch (RuntimeException | LinkageError unavailable) {
            finish("unavailable");
        }
    }

    void cancel(String id) {
        if (id != null && id.equals(request)) finish("cancel");
    }

    void finish(String choice) {
        if (request == null) return;
        String id = request;
        request = null;
        Dialog window = dialog;
        WebView web = page;
        dialog = null;
        page = null;
        try {
            if (window != null) {
                window.setOnDismissListener(null);
                window.dismiss();
            }
            if (web != null) {
                if (web.getParent() instanceof ViewGroup) ((ViewGroup) web.getParent()).removeView(web);
                web.destroy();
            }
        } finally {
            result.closed(id, choice);
        }
    }
}
