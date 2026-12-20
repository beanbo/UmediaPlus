using System;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;
using System.Xml.Linq;

internal sealed class GatewayWindow : Form {
    static readonly string root = AppDomain.CurrentDomain.BaseDirectory;
    static readonly string userDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"UmediaPlus-Gateway");
    static readonly string settingsFile = Path.Combine(userDir,"settings.xml");
    readonly ComboBox provider = new ComboBox();
    readonly TextBox model = new TextBox(), apiKey = Secret(), tmdb = Secret(), endpoint = new TextBox();
    readonly Label state = new Label(), address = new Label(), code = new Label();
    readonly Label updateState = new Label();
    readonly Button start = new Button(), stop = new Button(), install = new Button();
    readonly Button update = new Button();
    readonly CheckBox automatic = new CheckBox();
    readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer();
    readonly string session = Guid.NewGuid().ToString("N");
    readonly GatewayUpdate updater = new GatewayUpdate(userDir);
    readonly Version version = GatewayUpdate.VersionOf(Application.ExecutablePath);
    string pin;
    string mediaToken = Guid.NewGuid().ToString("N");
    Process child;
    GatewayRelease updateOffer;
    bool checking, closing, stopping, checkingUpdate, installingUpdate;
    static TextBox Secret() { return new TextBox { UseSystemPasswordChar = true }; }
    static string Protect(string value) {
        return Convert.ToBase64String(ProtectedData.Protect(Encoding.UTF8.GetBytes(value),null,DataProtectionScope.CurrentUser));
    }
    static string Unprotect(string value) {
        return string.IsNullOrEmpty(value) ? "" : Encoding.UTF8.GetString(ProtectedData.Unprotect(Convert.FromBase64String(value),null,DataProtectionScope.CurrentUser));
    }
    static string NewCode() {
        var b = new byte[4]; using (var rng = RandomNumberGenerator.Create()) rng.GetBytes(b);
        return (BitConverter.ToUInt32(b,0) % 100000000).ToString("D8");
    }
    static string[] Addresses() {
        return NetworkInterface.GetAllNetworkInterfaces().Where(n => n.OperationalStatus == OperationalStatus.Up &&
            (n.NetworkInterfaceType == NetworkInterfaceType.Ethernet || n.NetworkInterfaceType == NetworkInterfaceType.Wireless80211))
            .OrderByDescending(n => n.GetIPProperties().GatewayAddresses.Count > 0)
            .SelectMany(n => n.GetIPProperties().UnicastAddresses).Where(a => a.Address.AddressFamily == AddressFamily.InterNetwork)
            .Select(a => a.Address.ToString()).Distinct().ToArray();
    }
    bool Running { get { return child != null && !child.HasExited; } }
    GatewayWindow(string[] args) {
        Text = "Umedia+ — домашний шлюз"; AutoScaleMode = AutoScaleMode.Dpi; Font = new Font("Segoe UI",10);
        MinimumSize = new Size(585,580); Size = new Size(675,695); StartPosition = FormStartPosition.CenterScreen;
        var grid = new TableLayoutPanel { Dock=DockStyle.Fill, Padding=new Padding(18), ColumnCount=2, AutoScroll=true };
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute,180)); grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent,100)); Controls.Add(grid);
        provider.DropDownStyle=ComboBoxStyle.DropDownList; provider.Items.AddRange(new object[]{"Выключен","OpenAI","Anthropic","Gemini","Compatible"});
        Add(grid,"Адрес ПК для ТВ", address); Add(grid,"Код подключения",code);
        Add(grid,"Провайдер Троя",provider); Add(grid,"Модель",model); Add(grid,"API-ключ Троя",apiKey);
        Add(grid,"Адрес API (Compatible)", endpoint); Add(grid,"Ключ TMDB",tmdb);
        automatic.Text="Запускать шлюз при входе в Windows"; Add(grid,"Автозапуск",automatic);
        install.Text="Установить компоненты YouTube"; Add(grid,"YouTube",install);
        start.Text="Сохранить и запустить"; stop.Text="Остановить";
        var buttons=new FlowLayoutPanel {AutoSize=true,Dock=DockStyle.Fill}; start.AutoSize=true; stop.AutoSize=true;
        buttons.Controls.Add(start); buttons.Controls.Add(stop); Add(grid,"Шлюз",buttons);
        state.MaximumSize=new Size(400,0); Add(grid,"Состояние",state);
        update.Text="Проверить обновление"; Add(grid,"Шлюз "+version.ToString(3),update);
        updateState.MaximumSize=new Size(400,0); Add(grid,"",updateState);
        pin=NewCode(); LoadConfig(); code.Text=pin;
        var ips=Addresses(); address.Text=ips.Length>0 ? string.Join("   ",ips) : "Подключите ПК к домашней сети";
        start.Click += async (s,e) => await Apply(true);
        stop.Click += async (s,e) => { try { await StopOwned(); } catch(Exception ex) { state.Text=ex.Message; } };
        install.Click += async (s,e) => await InstallYouTube();
        update.Click += async (s,e) => {
            if (updateOffer == null) await CheckUpdate(); else await InstallUpdate();
        };
        provider.SelectedIndexChanged += (s,e) => { apiKey.Clear(); model.Text=DefaultModel(provider.Text); endpoint.Enabled=provider.Text=="Compatible"; };
        endpoint.Enabled=provider.Text=="Compatible";
        timer.Interval=3000; timer.Tick += async (s,e) => await Check(); timer.Start();
        Shown += async (s,e) => {
            bool restarted = args.Contains("--updated") || args.Contains("--update-restored");
            if (args.Contains("--start")) await Apply(!restarted);
            if (args.Contains("--updated")) updateState.Text="Шлюз обновлён до "+version.ToString(3)+".";
            else if (args.Contains("--update-restored")) updateState.Text="Обновление не применилось. Восстановлена версия "+version.ToString(3)+".";
            else await CheckUpdate();
        };
        FormClosing += async (s,e) => {
            if (installingUpdate && !closing) { e.Cancel=true; return; }
            if (closing || !Running) return; e.Cancel=true; Enabled=false;
            try { await StopOwned(); closing=true; Close(); } catch(Exception ex) { Enabled=true; state.Text=ex.Message; } };
    }
    static void Add(TableLayoutPanel grid,string caption,Control control) {
        int row=grid.RowCount++; grid.RowStyles.Add(new RowStyle(SizeType.AutoSize));
        var label=new Label {Text=caption,AutoSize=true,Anchor=AnchorStyles.Left,Margin=new Padding(2,9,6,9)};
        control.Margin=new Padding(2,5,2,5); control.Dock=DockStyle.Fill; control.AutoSize=true;
        grid.Controls.Add(label,0,row); grid.Controls.Add(control,1,row);
    }
    static string DefaultModel(string name) {
        switch(name) { case "OpenAI": return "gpt-5.4-mini"; case "Anthropic":return "claude-haiku-5-5"; case "Gemini":return "gemini-3.5-flash-lite"; default:return ""; }
    }
    void LoadConfig() {
        provider.SelectedIndex=0;
        if(!File.Exists(settingsFile)) { state.Text="Готов к первому запуску.";return; }
        var x=XElement.Load(settingsFile);
        var saved=(string)x.Element("provider"); if(provider.Items.Contains(saved)) provider.SelectedItem=saved;
        model.Text=(string)x.Element("model") ?? ""; endpoint.Text=(string)x.Element("base") ?? "";
        apiKey.Text=Unprotect((string)x.Element("apiKey")); tmdb.Text=Unprotect((string)x.Element("tmdb"));
        mediaToken=Unprotect((string)x.Element("mediaToken")); if(mediaToken.Length!=32) mediaToken=Guid.NewGuid().ToString("N");
        pin=Unprotect((string)x.Element("code")); if(pin.Length!=8) pin=NewCode();
        automatic.Checked=(string)x.Element("auto")=="1"; state.Text="Настройки загружены.";
    }
    void SaveConfig() {
        Directory.CreateDirectory(userDir);
        var x=new XElement("gateway",new XElement("provider",provider.Text),new XElement("model",model.Text.Trim()),
            new XElement("base",endpoint.Text.Trim()),new XElement("apiKey",Protect(apiKey.Text.Trim())),
            new XElement("mediaToken",Protect(mediaToken)),new XElement("tmdb",Protect(tmdb.Text.Trim())),new XElement("code",Protect(pin)),new XElement("auto",automatic.Checked?"1":"0"));
        string temp=settingsFile+".new"; x.Save(temp);
        if(File.Exists(settingsFile)) File.Replace(temp,settingsFile,null); else File.Move(temp,settingsFile);
        using(var key=Microsoft.Win32.Registry.CurrentUser.CreateSubKey(@"Software\Microsoft\Windows\CurrentVersion\Run")) {
            if(automatic.Checked) key.SetValue("UmediaPlusPublicGateway","\""+Application.ExecutablePath+"\" --start");
            else key.DeleteValue("UmediaPlusPublicGateway",false);
        }
    }
    async Task Apply(bool save) {
        if(provider.SelectedIndex>0 && (model.Text.Trim().Length==0 || apiKey.Text.Trim().Length==0)) {
            state.Text="Для Троя укажите модель и API-ключ или выберите «Выключен».";return;
        }
        Uri custom;
        if(provider.Text=="Compatible" && (!Uri.TryCreate(endpoint.Text.Trim(),UriKind.Absolute,out custom) ||
            custom.Scheme!="https" || custom.UserInfo!="" || custom.Query!="" || custom.Fragment!="")) {
            state.Text="Введите адрес HTTPS из документации провайдера, обычно он заканчивается на /v1.";return;
        }
        start.Enabled=false;
        try {
            await StopOwned();
            if(IPGlobalProperties.GetIPGlobalProperties().GetActiveTcpListeners().Any(ep=>ep.Port==8770)) {
                state.Text="Порт 8770 уже использует другая программа. Закройте её или другой экземпляр шлюза.";return;
            }
            if (save) SaveConfig();
            var info = new ProcessStartInfo(Path.Combine(root,"ump_server.exe")) { WorkingDirectory=root, UseShellExecute=false,CreateNoWindow=true };
            var env=info.EnvironmentVariables;
            foreach(string k in env.Keys.Cast<string>().Where(k=>k.StartsWith("UMP_",StringComparison.OrdinalIgnoreCase)).ToArray()) env.Remove(k);
            env["UMP_BIND"]="0.0.0.0"; env["UMP_TOKEN"]=pin; env["UMP_LAUNCH_SESSION"]=session; env["UMP_MEDIA_TOKEN"]=mediaToken;
            env["UMP_DATA_DIR"]=Path.Combine(userDir,"media"); env["UMP_ENV_FILE"]=Path.Combine(userDir,"no-dotenv");
            env["UMP_UMEDIA_CATALOG"]="1"; env["UMP_TROY_PROVIDER"]=provider.Text; env["UMP_TROY_MODEL"]=model.Text.Trim();
            env["UMP_TROY_API_KEY"]=apiKey.Text.Trim(); env["UMP_TROY_BASE"]=endpoint.Text.Trim(); env["UMP_TMDB_KEY"]=tmdb.Text.Trim();
            var yt=Path.Combine(userDir,"youtube","yt-dlp.exe"); var deno=Path.Combine(userDir,"youtube","deno.exe");
            env["UMP_YTMUSIC"]=File.Exists(yt) && File.Exists(deno) ? "1" : "0";
            if(env["UMP_YTMUSIC"]=="1") { env["UMP_YTDLP"]=yt; env["UMP_YTDLP_JS_RUNTIMES"]="deno:"+deno; }
            var prep=Path.Combine(userDir,"prepare","Scripts","python.exe");
            if(File.Exists(prep)) {
                env["UMP_PYTHON"]=prep;
                env["UMP_PREPARE_SCRIPT"]=Path.Combine(root,"tools","prepare_episode.py");
                var rec=Path.Combine(root,"tools","recognize_song.py");
                if(File.Exists(rec)) env["UMP_RECOGNIZE_SCRIPT"]=rec;
                var intro=Path.Combine(root,"tools","detect_intro.py");
                if(File.Exists(intro)) env["UMP_INTRO_SCRIPT"]=intro;
                var cred=Path.Combine(root,"tools","detect_credits.py");
                if(File.Exists(cred)) env["UMP_CREDITS_SCRIPT"]=cred;
            }
            child=Process.Start(info); state.Text="Запускается. Первый каталог может загружаться несколько минут."; stop.Enabled=true;
        } catch(Exception ex) { state.Text="Ошибка запуска: "+ex.Message; } finally { start.Enabled=true; }
    }
    async Task<string> Api(string route,bool post) {
        var req=(HttpWebRequest)WebRequest.Create("http://127.0.0.1:8770/api/public/"+route);
        req.Proxy=null; req.AllowAutoRedirect=false; req.Timeout=2500; req.ReadWriteTimeout=2500;
        req.Headers["X-UMP-Token"]=pin; req.Headers["X-UMP-Session"]=session;
        if(post) { req.Method="POST";req.ContentLength=0; }
        return await Task.Run(()=>{using(var r=req.GetResponse()) using(var reader=new StreamReader(r.GetResponseStream())) return reader.ReadToEnd();});
    }
    async Task Check() {
        if (stopping || installingUpdate) return;
        stop.Enabled=Running;
        if(child!=null && child.HasExited) { state.Text="Шлюз завершился. Проверьте, что ZIP распакован целиком, и повторите запуск.";child.Dispose(); child=null; }
        if(checking || !start.Enabled || !Running) return;
        checking=true;
        try { var reply=await Api("status",false); if(reply.Contains("\"UmediaPlus\"")) state.Text="Работает. Введите на ТВ адрес ПК и код подключения."; }
        catch(WebException) { if(Running) state.Text="Шлюз запускается. Ожидаю ответ."; }
        finally {checking=false;}
    }
    async Task StopOwned() {
        if(!Running) return;
        var owned=child;
        stopping=true; stop.Enabled=false;
        try {
            try { await Api("stop",true); } catch(WebException) { if(!owned.HasExited) state.Text="Ожидаю завершения шлюза…"; }
            if(!await Task.Run(()=>owned.WaitForExit(15000))) throw new IOException("Шлюз завершает фоновые операции. Подождите и повторите.");
            if(child==owned) { child=null; owned.Dispose(); }
            state.Text="Остановлен.";
        } finally { stopping=false; stop.Enabled=Running; }
    }
    async Task InstallYouTube() {
        install.Enabled=false;
        try {
            state.Text="Скачиваются yt-dlp и Deno с GitHub…"; await YouTubeTools.Install(Path.Combine(userDir,"youtube"));
            state.Text="YouTube готов. Нажмите «Сохранить и запустить».";
        } catch(Exception ex) {state.Text="Компоненты YouTube: "+ex.Message;} finally {install.Enabled=true;}
    }

    async Task CheckUpdate() {
        if (checkingUpdate || installingUpdate) return;
        checkingUpdate=true; update.Enabled=false;
        updateState.Text="Проверяю GitHub…";
        try {
            updateOffer=await Task.Run(()=>updater.Check(version,root));
            if (IsDisposed) return;
            update.Text=updateOffer==null ? "Проверить обновление" : "Обновить";
            updateState.Text=updateOffer==null ? "Установлена актуальная версия шлюза."
                : "Обновление найдено. После установки шлюз перезапустится.";
        } catch (Exception ex) {
            if (!IsDisposed) updateState.Text=ex is WebException ? "GitHub недоступен. Повторите проверку позже." : ex.Message;
        } finally {
            checkingUpdate=false;
            if (!IsDisposed) update.Enabled=true;
        }
    }

    async Task InstallUpdate() {
        if (installingUpdate || checkingUpdate || stopping || !start.Enabled || !install.Enabled) return;
        installingUpdate=true;
        update.Enabled=start.Enabled=stop.Enabled=install.Enabled=false;
        updateState.Text="Скачиваю и проверяю файлы шлюза…";
        ProcessStartInfo previous = null;
        try {
            var offer=updateOffer;
            string slot=await Task.Run(()=>updater.Prepare(offer,version));
            if (slot==null) {
                updateOffer=null; update.Text="Проверить обновление";
                updateState.Text="Установлена актуальная версия шлюза.";
                return;
            }
            await Task.Run(()=> {
                using(var probe=Process.Start(new ProcessStartInfo(Path.Combine(slot,GatewayUpdate.Executable),"--check-staged") {
                    WorkingDirectory=slot, UseShellExecute=false, CreateNoWindow=true
                })) {
                    if (probe==null) throw new IOException("Windows не запустила проверку новой версии.");
                    if (!probe.WaitForExit(15000)) {
                        probe.Kill();
                        throw new IOException("Новая версия не успела пройти проверку.");
                    }
                    if (probe.ExitCode!=0) throw new IOException("Новая версия не прошла проверку запуска.");
                }
            });
            previous=Running ? child.StartInfo : null;
            updateState.Text="Устанавливаю обновление и перезапускаю шлюз…";
            await StopOwned();
            updater.StartInstall(slot,root,previous!=null);
            closing=true;
            Close();
        } catch (Exception ex) {
            try { if (!Running && previous!=null) child=Process.Start(previous); }
            catch (Exception failure) { state.Text="Не удалось перезапустить шлюз. "+failure.Message; }
            updateState.Text=ex is WebException ? "Загрузка с GitHub прервалась. Нажмите «Обновить» ещё раз." : ex.Message;
        } finally {
            installingUpdate=false;
            if (!IsDisposed) { update.Enabled=start.Enabled=install.Enabled=true; stop.Enabled=Running; }
        }
    }

    [STAThread] static void Main(string[] args) {
        Application.EnableVisualStyles(); Application.SetCompatibleTextRenderingDefault(false);
        bool apply=args.Contains("--apply-update"), recover=args.Contains("--recover-update");
        bool probe=args.Contains("--check-staged"), check=args.Contains("--check") || probe;
        try {
            if (probe) {
                using(var form=new GatewayWindow(args)) form.CreateControl();
                return;
            }
            using(var mutex=new Mutex(false,@"Local\UmediaPlusPublicGateway-"+Environment.UserName)) {
                bool acquired;
                try { acquired=mutex.WaitOne(apply || recover || args.Contains("--wait-update") ? 45000 : 0); }
                catch (AbandonedMutexException) { acquired=true; }
                if (!acquired) {
                    if (!check) MessageBox.Show("Окно шлюза уже открыто.","Umedia+");
                    return;
                }
                try {
                    var updater=new GatewayUpdate(userDir);
                    if (apply || recover) { updater.FinishInstall(root,recover); return; }
                    if (!check && updater.ResumeInterrupted(root)) return;
                    using(var form=new GatewayWindow(args)) {
                        if (check) { form.CreateControl(); return; }
                        Application.Run(form);
                    }
                } finally { mutex.ReleaseMutex(); }
            }
        } catch (Exception ex) {
            if (!check) MessageBox.Show(ex.Message,"Umedia+");
            Environment.ExitCode=1;
        }
    }
}
