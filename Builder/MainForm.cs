using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace NitroBuilder
{
    internal sealed class MainForm : Form
    {
        private static readonly Color Ink = Color.FromArgb(22, 23, 28);
        private static readonly Color PanelColor = Color.FromArgb(34, 36, 44);
        private static readonly Color FieldColor = Color.FromArgb(25, 26, 33);
        private static readonly Color Light = Color.FromArgb(241, 238, 232);
        private static readonly Color Muted = Color.FromArgb(181, 181, 191);
        private static readonly Color Orange = Color.FromArgb(255, 150, 56);
        private static readonly Color Gold = Color.FromArgb(242, 195, 114);
        private readonly List<Action> translations = new List<Action>();
        private readonly TextBox ipa = Field(), destination = Field();
        private readonly RichTextBox log = new RichTextBox();
        private readonly Label status = new Label(), counter = new Label();
        private readonly StageBar progress = new StageBar();
        private readonly TableLayoutPanel grid = new TableLayoutPanel();
        private Button cancel, language, apk, copyLog;
        private string currentJournal;
        private CancellationTokenSource cancellation;
        private bool french = System.Globalization.CultureInfo.CurrentUICulture.TwoLetterISOLanguageName == "fr";
        private string currentFr = "Prêt", currentEn = "Ready";

        internal MainForm()
        {
            Text = "Nitro Kart 3D Recomp Builder 1.1.8";
            StartPosition = FormStartPosition.CenterScreen;
            AutoScaleMode = AutoScaleMode.Dpi;
            ClientSize = new Size(900, 635);
            MinimumSize = new Size(750, 510);
            BackColor = Ink; ForeColor = Light;
            Font = new Font("Segoe UI", 10);
            BuildInterface();
            Translate();
        }

        private string T(string fr, string en) { return french ? fr : en; }
        private void Bind(Control control, string fr, string en)
        { translations.Add(() => control.Text = T(fr, en)); }

        private static TextBox Field()
        {
            return new TextBox { Dock = DockStyle.Fill, BackColor = FieldColor, ForeColor = Light,
                BorderStyle = BorderStyle.FixedSingle, Margin = new Padding(0, 4, 0, 4) };
        }

        private Label LabelOf(string fr, string en, Color color)
        {
            var label = new Label { AutoSize = true, ForeColor = color, Margin = new Padding(0, 0, 0, 5) };
            Bind(label, fr, en);
            return label;
        }

        private Button ButtonOf(string fr, string en, EventHandler click, bool primary = false)
        {
            var button = new AccessibleButton { FlatStyle = FlatStyle.Flat, AutoSize = true, Padding = new Padding(9, 3, 9, 3),
                Margin = new Padding(0, 0, 8, 4), Cursor = Cursors.Hand,
                ForeColor = primary ? Ink : Light, BackColor = primary ? Orange : PanelColor };
            button.FlatAppearance.BorderColor = primary ? Orange : Color.FromArgb(77, 79, 88);
            button.Click += click; Bind(button, fr, en);
            return button;
        }

        private void BuildInterface()
        {
            var header = new Panel { Dock = DockStyle.Top, Height = 126, BackColor = FieldColor };
            var title = new Label { AutoSize = true, Text = "NITROKART3D   /   RECOMP BUILDER",
                Font = new Font("Segoe UI Semibold", 22), ForeColor = Light };
            var subtitle = LabelOf("Générateur Windows 1.1.8", "Windows Builder 1.1.8", Gold);
            language = ButtonOf("English", "Français", (s, e) => { french = !french; Translate(); });
            language.AutoSize = true;
            language.MinimumSize = new Size(98, 36);
            Action layoutHeader = () =>
            {
                int pad = Math.Max(20, (int)Math.Round(25 * header.DeviceDpi / 96.0));
                int gap = Math.Max(8, (int)Math.Round(9 * header.DeviceDpi / 96.0));
                float titleSize = 22f;
                int available = Math.Max(1, header.ClientSize.Width - 2 * pad);
                using (var graphics = header.CreateGraphics())
                {
                    while (titleSize > 11f)
                    {
                        using (var trial = new Font("Segoe UI Semibold", titleSize))
                            if (TextRenderer.MeasureText(graphics, title.Text, trial).Width <= available) break;
                        titleSize -= .5f;
                    }
                }
                if (Math.Abs(title.Font.Size - titleSize) > .01f)
                {
                    var previous = title.Font;
                    title.Font = new Font("Segoe UI Semibold", titleSize);
                    previous.Dispose();
                }
                title.Location = new Point(pad, gap);
                subtitle.Location = new Point(pad + 4, title.Bottom + gap);
                language.Location = new Point(Math.Max(pad, header.ClientSize.Width - language.Width - pad),
                    subtitle.Top + Math.Max(0, (subtitle.Height - language.Height) / 2));
                int required = Math.Max(subtitle.Bottom, language.Bottom) + gap + 3;
                if (header.Height != required) header.Height = required;
            };
            header.SizeChanged += (s, e) => layoutHeader();
            language.SizeChanged += (s, e) => layoutHeader();
            header.Paint += (s, e) =>
            {
                int width = header.ClientSize.Width;
                int tile = Math.Max(1, (int)Math.Round(15 * e.Graphics.DpiX / 96.0));
                int right = width - Math.Max(10, tile / 2);
                int left = Math.Max(title.Right + tile, right - tile * 15);
                for (int y = 0; y < 4; y++)
                for (int x = 0; x < 15; x++)
                {
                    int px = right - (15 - x) * tile;
                    if (px < left) continue;
                    Color color = (x + y) % 2 == 0 ? Color.FromArgb(79, 52, 41) : Color.FromArgb(40, 36, 38);
                    using (var brush = new SolidBrush(color)) e.Graphics.FillRectangle(brush, px, y * tile, tile, tile);
                }
                using (var pen = new Pen(Orange, 2)) e.Graphics.DrawLine(pen, 0, header.ClientSize.Height - 2, width, header.ClientSize.Height - 2);
            };
            header.Controls.Add(title); header.Controls.Add(subtitle); header.Controls.Add(language);
            language.BringToFront();
            header.HandleCreated += (s, e) => layoutHeader();
            Shown += (s, e) => layoutHeader();
            translations.Add(layoutHeader);

            var scroll = new Panel { Dock = DockStyle.Fill, BackColor = Ink, AutoScroll = true, Padding = new Padding(24, 15, 23, 8) };
            grid.Dock = DockStyle.Top; grid.AutoSize = true; grid.AutoSizeMode = AutoSizeMode.GrowAndShrink;
            grid.ColumnCount = 1; grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            scroll.Controls.Add(grid);
            Controls.Add(scroll); Controls.Add(header);

            AddHeading("Fichiers et dossiers", "Files and folders");
            AddPath(ipa, "IPA Nitro Kart 3D v1.7.7", "Nitro Kart 3D v1.7.7 IPA", () => { if (cancellation == null) ChooseFile(ipa, "IPA (*.ipa)|*.ipa"); });
            AddPath(destination, "Dossier de destination", "Output folder", () => { if (cancellation == null) ChooseFolder(destination); });
            destination.Text = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), "NitroKart3D Builder");

            apk = ButtonOf("Générer l’APK Android 2.2.1", "Build Android APK 2.2.1", async (s, e) =>
            {
                string input = ipa.Text.Trim();
                if (input.Length == 0) { SetStatus("Sélectionnez l’IPA 1.7.7.", "Select the 1.7.7 IPA."); return; }
                await StartAction((output, run) => Game.Build(input, output, run));
            }, true);
            cancel = ButtonOf("Annuler", "Cancel", (s, e) => CancelAction());
            copyLog = ButtonOf("Copier le journal", "Copy log", (s, e) => CopyLog());
            copyLog.Enabled = false;
            log.TextChanged += (s, e) => copyLog.Enabled = log.TextLength > 0;
            apk.Font = new Font("Segoe UI Semibold", 12);
            apk.Padding = new Padding(18, 8, 18, 8);
            apk.Margin = new Padding(0, 0, 8, 12);
            var primaryRow = new FlowLayoutPanel { AutoSize = true, Dock = DockStyle.Fill, WrapContents = false, Margin = new Padding(0) };
            cancel.Enabled = false; cancel.Visible = false;
            primaryRow.Controls.Add(apk);
            primaryRow.Controls.Add(cancel);
            primaryRow.Controls.Add(copyLog);
            Add(primaryRow);
            var hint = LabelOf("Les dépendances sont préparées automatiquement si nécessaire.",
                "Dependencies are prepared automatically when needed.", Muted);
            hint.Margin = new Padding(0, 0, 0, 12);
            Add(hint);

            var state = new TableLayoutPanel { Dock = DockStyle.Fill, AutoSize = true, ColumnCount = 2,
                Margin = new Padding(0, 0, 0, 3) };
            state.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            state.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            status.AutoSize = true; status.ForeColor = Gold; status.Margin = new Padding(0);
            counter.AutoSize = true; counter.ForeColor = Muted; counter.Margin = new Padding(0);
            state.Controls.Add(status, 0, 0); state.Controls.Add(counter, 1, 0);
            Add(state);
            progress.Dock = DockStyle.Fill; progress.Height = 12; progress.Maximum = 1;
            progress.Margin = new Padding(0, 0, 0, 7); Add(progress);
            Add(LabelOf("Journal", "Log", Light));
            log.Height = 205; log.Dock = DockStyle.Fill; log.Margin = new Padding(0);
            log.BackColor = FieldColor; log.ForeColor = Light; log.Font = new Font("Consolas", 9);
            log.DetectUrls = false; log.ReadOnly = true; log.WordWrap = false; log.BorderStyle = BorderStyle.FixedSingle;
            Add(log);
            FormClosing += (s, e) =>
            {
                if (cancellation == null) return;
                e.Cancel = true;
                CancelAction();
            };
        }

        private void AddHeading(string fr, string en)
        {
            var label = LabelOf(fr, en, Gold);
            label.Font = new Font("Segoe UI Semibold", 11);
            label.Margin = new Padding(0, 0, 0, 4);
            Add(label);
        }

        private void AddPath(TextBox field, string fr, string en, Action browse)
        {
            var row = new TableLayoutPanel { ColumnCount = 3, RowCount = 1, AutoSize = false, Dock = DockStyle.Fill, BackColor = PanelColor,
                Padding = new Padding(10, 4, 6, 3), Margin = new Padding(0, 0, 0, 4) };
            row.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            row.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            row.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            row.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            var label = LabelOf(fr, en, Light);
            label.Anchor = AnchorStyles.Left; label.Margin = new Padding(0, 0, 6, 0);
            var button = ButtonOf("Parcourir…", "Browse…", (s, e) => browse());
            button.Margin = new Padding(8, 0, 0, 0);
            row.Controls.Add(label, 0, 0); row.Controls.Add(field, 1, 0); row.Controls.Add(button, 2, 0);
            translations.Add(() => field.AccessibleName = T(fr, en));
            translations.Add(() => row.Height = Math.Max(label.PreferredHeight, Math.Max(field.PreferredHeight, button.PreferredSize.Height)) + row.Padding.Vertical + 4);
            Add(row);
        }

        private void Add(Control control)
        {
            int row = grid.RowCount++;
            grid.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            grid.Controls.Add(control, 0, row);
        }

        private void Translate()
        {
            foreach (var apply in translations) apply();
            status.Text = T(currentFr, currentEn);
            grid.PerformLayout();
        }

        private void SetStatus(string fr, string en)
        { currentFr = fr; currentEn = en; status.Text = T(fr, en); }

        private void ChooseFile(TextBox field, string filter)
        {
            using (var picker = new OpenFileDialog { Filter = filter, CheckFileExists = true, RestoreDirectory = true })
                if (picker.ShowDialog(this) == DialogResult.OK) field.Text = picker.FileName;
        }

        private void ChooseFolder(TextBox field)
        {
            using (var picker = new FolderBrowserDialog { ShowNewFolderButton = true })
            {
                if (Directory.Exists(field.Text)) picker.SelectedPath = field.Text;
                if (picker.ShowDialog(this) == DialogResult.OK) field.Text = picker.SelectedPath;
            }
        }

        private void CancelAction()
        {
            if (cancellation == null) return;
            cancel.Enabled = false;
            cancellation.Cancel();
            SetStatus("Annulation en cours", "Cancelling");
        }

        private async Task StartAction(Func<string, Run, string> operation, string journalRoot = null)
        {
            if (cancellation != null) return;
            string path = journalRoot ?? destination.Text.Trim();
            if (path.Length == 0) { SetStatus("Sélectionnez une destination.", "Select an output folder."); return; }
            cancellation = new CancellationTokenSource();
            var token = cancellation.Token;
            apk.Enabled = false;
            ipa.ReadOnly = destination.ReadOnly = true;
            cancel.Visible = true; cancel.Enabled = true;
            currentJournal = null;
            log.Clear(); counter.Text = ""; progress.Value = 0;
            SetStatus("Préparation", "Preparing");
            bool localizedFrench = french;
            try
            {
                await Task.Run(() =>
                {
                    Directory.CreateDirectory(path);
                    string journal = Path.Combine(path, "NitroBuilder-" + DateTime.UtcNow.ToString("yyyyMMdd-HHmmss")
                        + "-" + Guid.NewGuid().ToString("N").Substring(0, 8) + ".log");
                    currentJournal = journal;
                    using (var writer = new StreamWriter(new FileStream(journal, FileMode.CreateNew, FileAccess.Write, FileShare.Read), Run.Utf8))
                    using (var mirror = new Mirror(writer, message => Post(() => Append(message))))
                    {
                        var run = new Run(token, (done, total, fr, en, bytes) => Post(() =>
                        {
                            if (token.IsCancellationRequested) return;
                            SetStatus(fr, en);
                            progress.Maximum = Math.Max(total, 1);
                            progress.Value = Math.Min(done, progress.Maximum);
                            counter.Text = bytes ? string.Format("{0:N0} / {1:N0} B", done, total) : done + " / " + total;
                        }), mirror);
                        run.Log(journal);
                        try { run.Log("RESULT " + operation(path, run)); }
                        catch (OperationCanceledException) { run.Log("CANCELLED"); throw; }
                        catch (Exception ex) { run.Log(Actions.Explain(ex, localizedFrench)); run.Log(ex.ToString()); throw; }
                    }
                }, token);
                SetStatus("Terminé", "Finished");
                progress.Value = progress.Maximum;
            }
            catch (OperationCanceledException) { SetStatus("Annulé", "Cancelled"); }
            catch (Exception ex) { SetStatus("Échec", "Failed"); Append(Actions.Explain(ex, french)); }
            finally
            {
                cancellation.Dispose(); cancellation = null;
                apk.Enabled = true;
                ipa.ReadOnly = destination.ReadOnly = false;
                cancel.Enabled = false; cancel.Visible = false;
            }
        }

        private void Post(Action call)
        { if (!IsDisposed && IsHandleCreated) BeginInvoke(call); }

        private void CopyLog()
        {
            try
            {
                string text = currentJournal != null && File.Exists(currentJournal)
                    ? File.ReadAllText(currentJournal, Run.Utf8) : log.Text;
                if (text.Length == 0) return;
                Clipboard.SetText(text);
                SetStatus("Journal copié", "Log copied");
            }
            catch (IOException) { SetStatus("Impossible de copier le journal", "Could not copy the log"); }
            catch (UnauthorizedAccessException) { SetStatus("Impossible de copier le journal", "Could not copy the log"); }
            catch (System.Runtime.InteropServices.ExternalException) { SetStatus("Impossible de copier le journal", "Could not copy the log"); }
        }

        private void Append(string line)
        {
            if (log.TextLength > 260000) { log.Select(0, Math.Min(log.TextLength, 90000)); log.SelectedText = ""; }
            log.AppendText(line + Environment.NewLine);
            log.SelectionStart = log.TextLength; log.ScrollToCaret();
        }

        internal async Task Smoke(string path)
        {
            destination.Clear();
            french = true;
            Translate();
            if (cancel.Visible || copyLog.Enabled || apk.Text != "Générer l’APK Android 2.2.1" || copyLog.Text != "Copier le journal")
                throw new InvalidOperationException("French initial controls are incorrect.");
            if (!language.Visible || !language.Parent.ClientRectangle.Contains(language.Bounds))
                throw new InvalidOperationException("Language selector is outside the header.");
            CaptureWindow(path);
            language.PerformClick();
            if (french || language.Text != "Français" || apk.Text != "Build Android APK 2.2.1" || copyLog.Text != "Copy log" || ipa.AccessibleName.IndexOf("IPA", StringComparison.Ordinal) < 0)
                throw new InvalidOperationException("Language switch failed.");
            CaptureWindow(Path.ChangeExtension(path, ".en.png"));
            destination.Text = Path.Combine(Path.GetDirectoryName(path), "ui-operation");
            var busy = StartAction((output, run) => { Thread.Sleep(300); return "ok"; });
            if (!cancel.Visible || !cancel.Enabled || apk.Enabled)
                throw new InvalidOperationException("Busy controls are incorrect.");
            CaptureWindow(Path.ChangeExtension(path, ".busy.png"));
            await busy;
            if (cancel.Visible || !apk.Enabled || !copyLog.Enabled)
                throw new InvalidOperationException("Idle controls were not restored.");
            var cancelled = StartAction((output, run) => { Thread.Sleep(300); run.Token.ThrowIfCancellationRequested(); return "unexpected"; });
            if (!cancel.Visible || !cancel.Enabled) throw new InvalidOperationException("Cancel action unavailable.");
            cancel.PerformClick();
            await cancelled;
            if (cancel.Visible || !apk.Enabled || status.Text != "Cancelled")
                throw new InvalidOperationException("Cancellation did not restore idle controls.");
        }

        private void CaptureWindow(string path)
        {
            PerformLayout();
            Refresh();
            using (var image = new Bitmap(Width, Height))
            {
                DrawToBitmap(image, new Rectangle(Point.Empty, image.Size));
                image.Save(path, ImageFormat.Png);
            }
        }

        private sealed class AccessibleButton : Button
        {
            protected override void OnPaint(PaintEventArgs e)
            {
                if (Enabled) { base.OnPaint(e); return; }
                e.Graphics.Clear(Color.FromArgb(54, 56, 64));
                using (var pen = new Pen(Color.FromArgb(112, 114, 124)))
                    e.Graphics.DrawRectangle(pen, 0, 0, Math.Max(0, Width - 1), Math.Max(0, Height - 1));
                TextRenderer.DrawText(e.Graphics, Text, Font, ClientRectangle, Color.FromArgb(203, 203, 210),
                    TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.SingleLine | TextFormatFlags.EndEllipsis);
            }
        }

        private sealed class StageBar : Control
        {
            private long value, maximum = 1;
            internal StageBar() { AccessibleRole = AccessibleRole.ProgressBar; DoubleBuffered = true; }
            internal long Maximum { get { return maximum; } set { maximum = value; Invalidate(); } }
            internal long Value
            {
                get { return value; }
                set { this.value = value; AccessibleDescription = value + " / " + maximum; Invalidate(); }
            }
            protected override void OnPaint(PaintEventArgs e)
            {
                using (var background = new SolidBrush(Color.FromArgb(52, 54, 64)))
                    e.Graphics.FillRectangle(background, ClientRectangle);
                using (var fill = new SolidBrush(Orange))
                    e.Graphics.FillRectangle(fill, 0, 0, Width * (float)value / maximum, Height);
            }
        }

        private sealed class Mirror : TextWriter
        {
            private readonly TextWriter file;
            private readonly Action<string> show;
            internal Mirror(TextWriter file, Action<string> show) { this.file = file; this.show = show; }
            public override System.Text.Encoding Encoding { get { return Run.Utf8; } }
            public override void WriteLine(string value) { file.WriteLine(value); show(value); }
            public override void Flush() { file.Flush(); }
        }
    }
}
