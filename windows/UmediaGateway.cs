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
    readonly Button start = new Button(), stop = new Button(), install = new Button();
    readonly CheckBox automatic = new CheckBox();
    readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer();
    readonly string session = Guid.NewGuid().ToString("N");
    string pin;
    string mediaToken = Guid.NewGuid().ToString("N");
    Process child;
    bool checking, closing, stopping;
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
    GatewayWindow() {
        Text = "Umedia+ — домашний шлюз"; AutoScaleMode = AutoScaleMode.Dpi; Font = new Font("Segoe UI",10);
        MinimumSize = new Size(585,580); Size = new Size(675,650); StartPosition = FormStartPosition.CenterScreen;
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
        pin=NewCode(); LoadConfig(); code.Text=pin;
        var ips=Addresses(); address.Text=ips.Length>0 ? string.Join("   ",ips) : "Подключите ПК к домашней сети";
        start.Click += async (s,e) => await Apply();
        stop.Click += async (s,e) => { try { await StopOwned(); } catch(Exception ex) { state.Text=ex.Message; } };
        install.Click += async (s,e) => await InstallYouTube();
        provider.SelectedIndexChanged += (s,e) => { apiKey.Clear(); model.Text=DefaultModel(provider.Text); endpoint.Enabled=provider.Text=="Compatible"; };
        endpoint.Enabled=provider.Text=="Compatible";
        timer.Interval=3000; timer.Tick += async (s,e) => await Check(); timer.Start();
        Shown += async (s,e) => { if (Environment.GetCommandLineArgs().Contains("--start")) await Apply(); };
        FormClosing += async (s,e) => { if (closing || !Running) return; e.Cancel=true; Enabled=false;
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
    async Task Apply() {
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
            SaveConfig();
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
            if(File.Exists(prep)) { env["UMP_PYTHON"]=prep; env["UMP_PREPARE_SCRIPT"]=Path.Combine(root,"tools","prepare_episode.py"); }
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
        if (stopping) return;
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
    [STAThread] static void Main(string[] args) {
        Application.EnableVisualStyles(); Application.SetCompatibleTextRenderingDefault(false);
        bool first;
        using(var mutex=new Mutex(true,@"Local\UmediaPlusPublicGateway-"+Environment.UserName,out first)) {
            if(!first){ MessageBox.Show("Окно шлюза уже открыто.","Umedia+");return; }
            try { using(var form=new GatewayWindow()) {
                if(args.Contains("--check")) { form.CreateControl(); return; }
                Application.Run(form);
            } } catch(Exception ex) { if(!args.Contains("--check")) MessageBox.Show(ex.Message,"Umedia+"); Environment.ExitCode=1; }
        }
    }
}
