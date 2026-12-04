package org.umediaplus;

import android.app.Activity;
import android.content.Context;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.webkit.JavascriptInterface;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;

import org.json.JSONException;
import org.json.JSONObject;
import java.io.ByteArrayInputStream;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.Proxy;
import java.net.URL;
import java.util.ArrayDeque;
import java.util.HashMap;
import java.util.concurrent.ConcurrentHashMap;

/** The same local, procedural renderer as the design preview. Only the authenticated Ear
 * connection can grant a short-lived binary resource to this particular WebView. */
final class TroyLiveScene extends FrameLayout {
    private static final String TAG = "TroyLiveScene";
    private static final String ORIGIN = "https://troy.invalid";
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final WebView web;
    private final ArrayDeque<JSONObject> deferred = new ArrayDeque<>();
    private final HashMap<String, String> requests = new HashMap<>(); // request -> resource, empty for built-ins
    private final ConcurrentHashMap<String, Resource> resources = new ConcurrentHashMap<>();
    private boolean active, ready, dead;
    private long fence;
    private volatile String session = "";
    private int turn, cards, lastMic = -2, lastVoice = -2;

    private static final class Resource {
        final String session, host, mime;
        final int port;
        Resource(String session, String host, int port, String mime) {
            this.session=session; this.host=host; this.port=port; this.mime=mime;
        }
    }

    static void setActive(ViewGroup root, boolean wanted) {
        TroyLiveScene scene = root.findViewWithTag(TAG);
        if (scene == null) {
            if (!wanted) return;
            scene = new TroyLiveScene(root.getContext());
            root.addView(scene, new ViewGroup.LayoutParams(-1,-1));
        }
        String id = UmpVoiceLink.liveVisualId;
        if (wanted && (!scene.active || !scene.session.equals(id))) scene.begin(id);
        else if (!wanted && scene.active) scene.finish();
    }

    public static void showResult(Activity activity, boolean visible) {
        activity.runOnUiThread(() -> {
            TroyLiveScene scene = activity.getWindow().getDecorView().findViewWithTag(TAG);
            if (scene != null) scene.setVisibility(visible ? INVISIBLE : VISIBLE);
        });
    }

    public static void event(Activity activity, String json) {
        activity.runOnUiThread(() -> {
            TroyLiveScene scene = activity.getWindow().getDecorView().findViewWithTag(TAG);
            if (scene == null) return;
            try { scene.receive(new JSONObject(json)); } catch (JSONException ignored) { }
        });
    }

    static boolean remoteKey(Activity activity, KeyEvent key) {
        final String command;
        switch (key.getKeyCode()) {
            case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER: command="ok"; break;
            case KeyEvent.KEYCODE_DPAD_LEFT: command="left"; break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: command="right"; break;
            case KeyEvent.KEYCODE_DPAD_UP: command="up"; break;
            case KeyEvent.KEYCODE_DPAD_DOWN: command="down"; break;
            case KeyEvent.KEYCODE_MEDIA_FAST_FORWARD: command="plus"; break;
            case KeyEvent.KEYCODE_MEDIA_REWIND: command="minus"; break;
            default: return false; // Back always reaches the normal Live stop handler in Qt.
        }
        TroyLiveScene scene=activity.getWindow().getDecorView().findViewWithTag(TAG);
        if (scene==null || !scene.active || scene.cards==0 || !scene.isShown()) return false;
        if (key.getAction()==KeyEvent.ACTION_DOWN && (!"ok".equals(command) || key.getRepeatCount()==0))
            scene.js("key("+JSONObject.quote(command)+")");
        return true;
    }

    @android.annotation.SuppressLint("SetJavaScriptEnabled")
    private TroyLiveScene(Context context) {
        super(context);
        setTag(TAG); setTranslationZ(3900f); setKeepScreenOn(true); setAlpha(0f);
        setFocusable(false); setDescendantFocusability(FOCUS_BLOCK_DESCENDANTS);
        web=new WebView(context); web.setBackgroundColor(0xff100f10); web.setFocusable(false);
        WebSettings settings=web.getSettings();
        settings.setJavaScriptEnabled(true); settings.setAllowFileAccess(false); settings.setAllowContentAccess(false);
        settings.setBlockNetworkLoads(true); settings.setCacheMode(WebSettings.LOAD_NO_CACHE);
        web.addJavascriptInterface(new ReceiptBridge(),"TroyHost");
        web.setWebViewClient(new WebViewClient() {
            @Override public boolean shouldOverrideUrlLoading(WebView w, WebResourceRequest r) { return true; }
            @Override public boolean shouldOverrideUrlLoading(WebView w, String url) { return true; }
            @Override public WebResourceResponse shouldInterceptRequest(WebView w, WebResourceRequest r) {
                Uri url=r.getUrl();
                if (!"https".equals(url.getScheme()) || !"troy.invalid".equals(url.getEncodedAuthority()) ||
                        !"GET".equals(r.getMethod()) || url.getQuery()!=null) return missing();
                try {
                    if (r.isForMainFrame() && "/scene".equals(url.getPath()))
                        return new WebResourceResponse("text/html","UTF-8",context.getAssets().open("troy-live.html"));
                    String path=url.getPath();
                    if (path!=null && path.matches("/media/[0-9a-f]{32}")) return resource(path.substring(7));
                } catch (IOException ignored) { }
                return missing();
            }
            @Override public void onPageFinished(WebView w,String url) {
                if (dead || !url.startsWith(ORIGIN+"/scene")) return;
                w.evaluateJavascript("typeof window.TroyTV === 'object'",value -> {
                    if (dead || !"true".equals(value)) { if (!dead) UmpListener.note("HAIKU Live scene: renderer unavailable"); return; }
                    ready=true; if (active) enterPage();
                });
            }
            @Override public boolean onRenderProcessGone(WebView w, RenderProcessGoneDetail detail) {
                UmpListener.note("HAIKU Live scene: renderer closed"); removeScene(); return true;
            }
        });
        addView(web,new FrameLayout.LayoutParams(-1,-1));
        web.loadUrl(ORIGIN+"/scene#tv");
    }

    private static WebResourceResponse missing() {
        return new WebResourceResponse("text/plain","UTF-8",404,"Not Found",null,new ByteArrayInputStream(new byte[0]));
    }

    private WebResourceResponse resource(String key) throws IOException {
        Resource asset=resources.get(key);
        if (asset==null || !asset.session.equals(session) || !asset.session.equals(UmpVoiceLink.liveVisualId)) return missing();
        HttpURLConnection conn=(HttpURLConnection)new URL("http",asset.host,asset.port,"/troy/live/visual/"+key).openConnection(Proxy.NO_PROXY);
        conn.setConnectTimeout(2500); conn.setReadTimeout(4500); conn.setInstanceFollowRedirects(false); conn.setUseCaches(false);
        try {
            long size=conn.getContentLength();
            if (conn.getResponseCode()!=200 || size<=0 || size>8*1024*1024 || !asset.mime.equals(conn.getContentType())) {
                conn.disconnect();return missing();
            }
            InputStream data=new FilterInputStream(conn.getInputStream()) {
                @Override public void close() throws IOException { try { super.close(); } finally { conn.disconnect(); } }
            };
            return new WebResourceResponse(asset.mime,null,data);
        } catch (IOException error) {conn.disconnect();throw error;}
    }

    private void begin(String id) {
        ui.removeCallbacksAndMessages(null); animate().cancel(); resetPending();
        active=true; session=id; turn=0; cards=0; lastMic=lastVoice=-2;
        if (ready) enterPage();
    }
    private void enterPage() {
        js("begin("+JSONObject.quote(session)+","+turn+")");
        animate().alpha(1f).setDuration(220).start();
        while (!deferred.isEmpty()) dispatch(deferred.removeFirst());
        ui.removeCallbacks(meter); ui.post(meter);
        UmpListener.note("HAIKU Live procedural scene ready id="+session);
    }
    private final Runnable meter=new Runnable() {
        @Override public void run() {
            if (!active||!ready||dead) return;
            int mic=Math.round(UmpTroy.micLevel*100), voice=UmpLiveAudio.playbackMeter();
            if (isShown() && (mic!=lastMic||voice!=lastVoice)) {
                lastMic=mic; lastVoice=voice;
                js("levels("+mic+","+voice+")");
            }
            ui.postDelayed(this,50);
        }
    };
    private void finish() {
        active=false;cards=0;ui.removeCallbacksAndMessages(null);resetPending();
        if (!ready) { removeScene(); return; }
        js("end()");ui.postDelayed(()->{if(!active)animate().alpha(0f).setDuration(230).start();},1060);
        ui.postDelayed(()->{if(!active)removeScene();},1320);
    }
    private void removeScene() { if (getParent() instanceof ViewGroup) ((ViewGroup)getParent()).removeView(this); }
    @Override protected void onDetachedFromWindow() {
        dead=true;active=false;ui.removeCallbacksAndMessages(null);animate().cancel();resetPending();
        web.removeJavascriptInterface("TroyHost");removeView(web);web.destroy();
        super.onDetachedFromWindow();
    }
    private void js(String expr) { if (ready&&!dead) web.evaluateJavascript("window.TroyTV."+expr,null); }
    private void resetPending() {
        for (String request:requests.keySet()) ack(request,false);
        requests.clear();resources.clear();deferred.clear();
    }
    private void ack(String request,boolean ok) {
        try {
            JSONObject reply=new JSONObject().put("op","visual_result").put("id",session).put("request",request).put("ok",ok);
            UmpVoiceLink.send(UmpVoiceLink.LIVE_CONTROL,reply.toString());
        } catch (JSONException ignored) { }
    }
    private void receive(JSONObject message) {
        if (!active || !session.equals(message.optString("id")) || !session.equals(UmpVoiceLink.liveVisualId)) return;
        int nextTurn=message.optInt("turn",-1);
        String op=message.optString("op"),request=message.optString("request");
        if (nextTurn<turn) return;
        if (nextTurn>turn) { resetPending();turn=nextTurn;js("turn("+turn+")"); }
        if ("turn".equals(op)) return;
        if ("think".equals(op)) { js("think()");return; }
        if ("cancel".equals(op)) {
            String key=requests.remove(request);if(key!=null)resources.remove(key);
            for (java.util.Iterator<JSONObject> it = deferred.iterator(); it.hasNext();) {
                if (request.equals(it.next().optString("request"))) it.remove();
            }
            js("cancel("+JSONObject.quote(request)+")");return;
        }
        if (!"visual".equals(op) || !request.matches("[0-9a-f]{16}")) return;
        if (!isShown() || requests.size()>=4) {ack(request,false);return;}
        String key=message.optString("resource");
        if (!key.isEmpty()) {
            String host=UmpVoiceLink.visualPeer(session),mime=message.optString("mime");
            int port=message.optInt("port",0);
            if (host.isEmpty()||!key.matches("[0-9a-f]{32}")|| port<1||port>65535||
                    !("image/jpeg".equals(mime)||"model/gltf-binary".equals(mime))) {ack(request,false);return;}
            resources.put(key,new Resource(session,host,port,mime));
        }
        requests.put(request,key);
        if (ready)dispatch(message);else deferred.addLast(message);
    }
    private void dispatch(JSONObject message) { js("present("+message.toString()+")"); }
    private void completeReceipt(String id,String request,boolean ok,int mask) {
        if (dead||!active||!session.equals(id)||!session.equals(UmpVoiceLink.liveVisualId))return;
        String key=requests.remove(request);if(key==null)return;
        resources.remove(key);cards=mask&3;
        boolean displayed=ok&&isShown();ack(request,displayed);
        UmpListener.note("HAIKU Live visual id="+id+" displayed="+displayed+" slots="+cards);
    }
    private final class ReceiptBridge {
        @JavascriptInterface public void presented(String id,String request,boolean ok,int mask) {
            ui.post(()->{
                if (dead||!active||!session.equals(id)||!session.equals(UmpVoiceLink.liveVisualId))return;
                if (!requests.containsKey(request))return;
                if (!ok||!isShown()){completeReceipt(id,request,false,mask);return;}
                // JS has decoded and laid out the card. Fence the WebView compositor too:
                // a new GL context can be slower than two JS animation frames on the TV.
                web.postVisualStateCallback(++fence,new WebView.VisualStateCallback(){
                    @Override public void onComplete(long serial){
                        if(dead||!requests.containsKey(request))return;
                        Runnable done=()->completeReceipt(id,request,true,mask);
                        if(android.os.Build.VERSION.SDK_INT>=29 && web.isHardwareAccelerated())
                            web.getViewTreeObserver().registerFrameCommitCallback(done);
                        else web.postOnAnimation(done);
                        web.invalidate();
                    }
                });
            });
        }
        @JavascriptInterface public void slots(String id,int mask) {
            ui.post(()->{if(!dead&&active&&session.equals(id))cards=mask&3;});
        }
    }
}
