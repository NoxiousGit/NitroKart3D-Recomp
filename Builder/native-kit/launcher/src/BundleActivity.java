package org.nitrokart3d.recomp;

import android.app.Activity;
import android.app.NativeActivity;
import android.animation.ValueAnimator;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.UriPermission;
import android.content.pm.PackageManager;
import android.media.MediaPlayer;
import android.net.Uri;
import android.os.Bundle;
import android.os.Build;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.content.res.ColorStateList;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Shader;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Insets;
import android.graphics.Rect;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.util.AtomicFile;
import android.util.Log;
import android.view.Display;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.VideoView;
import android.widget.Toast;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.lang.ref.WeakReference;
import java.nio.file.Files;
import java.util.List;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

public final class BundleActivity extends Activity {
    private Living living;
    private ImageView launchCover;
    private android.graphics.Bitmap launchFrame;
    private void releaseLaunchCover() {
        if(launchCover!=null){
            ((ViewGroup)launchCover.getParent()).removeView(launchCover);
            launchCover.setImageDrawable(null);launchCover=null;
        }
        if(launchFrame!=null){launchFrame.recycle();launchFrame=null;}
    }
    private void holdLauncher() {
        releaseLaunchCover();
        FrameLayout content=findViewById(android.R.id.content);
        int w=content.getWidth(),h=content.getHeight();
        if(w<=0||h<=0)return;
        try {
            launchFrame=android.graphics.Bitmap.createBitmap(w,h,android.graphics.Bitmap.Config.ARGB_8888);
            content.draw(new android.graphics.Canvas(launchFrame));
            launchCover=new ImageView(this);launchCover.setImageBitmap(launchFrame);
            launchCover.setScaleType(ImageView.ScaleType.FIT_XY);
            launchCover.setClickable(true);
            content.addView(launchCover,new FrameLayout.LayoutParams(-1,-1));
        } catch(OutOfMemoryError failure){releaseLaunchCover();}
    }
    @Override protected void onStop(){
        super.onStop();
        if(living!=null)living.stop();
        releaseLaunchCover();
    }

    private static final int PICK_ARCHIVE = 1;
    private static final int PICK_PACK = 2;
    private static final long ARCHIVE_BYTES = 10572297;
    private static final String ARCHIVE_SHA =
        "1694c8a249be4c062e2664b649ada70ee4fc18b4aed4db086b4ce392eff181e1";
    private static final String METADATA = "Payload/iFuse.app/Info.plist";
    private static final String METADATA_SHA =
        "6c0f7cd5c745c00729d95b6b926620821f323bffec544c0dd672abc364b90c68";
    private static final int METADATA_BYTES = 1300;
    private static final String VFS = "Payload/iFuse.app/data.vfs";
    private static final long VFS_BYTES = 6858192;
    private static final String VFS_SHA = "abbaadada92529e37a9b42ddb57ef037b64ac5926d86909dc7be423fee2b2046";
    private static final String MOVIE = "Payload/iFuse.app/cbnkintroconv.mp4";
    private static final long MOVIE_BYTES = 3233362;
    private static final String MOVIE_SHA = "ee9e36bd98a052deef68a1261202f990112e9b09f77f866af7eed8868f0f4a02";
    private static final String FRAME_RATE = "frameRate120";
    private static final String WIDE = "widescreen";
    private static final String HD = "hdPack";
    // Activity.getPreferences() names its file using the launcher's local
    // class name, which differs when the isolated package has another ID.
    private static SharedPreferences launcherPreferences(Context context) {
        String name = BundleActivity.class.getName();
        String prefix = context.getPackageName() + ".";
        if (name.startsWith(prefix)) name = name.substring(prefix.length());
        return context.getSharedPreferences(name, MODE_PRIVATE);
    }
    private static final String REPOSITORY = "https://github.com/NoxiousGit/NitroKart3D-Recomp";
    private static final int BACKGROUND = 0xff110f12;
    private static final int PANEL = 0xff1e191e;
    private static final int BORDER = 0xff3d3036;
    private static final int TEXT = 0xfffff4eb;
    private static final int SUBTLE = 0xffc9b9b6;
    private static final int GOLD = 0xffffc575;
    private static final int ACCENT = 0xffffa342;
    private static final int INK = 0xff281207;
    private TextView status;
    private Button choose;
    private Button play;
    private Switch frameRateSwitch;
    private Switch widescreenSwitch;
    private Switch hdSwitch;
    private TextView packLabel;
    private Button packImport;
    private Button packRemoval;
    private GraphicsPackStore packs;
    private TextView packStatus;
    private TextView packCompatibility;
    private TextView preparation;
    private ProgressBar progress;
    private static WeakReference<BundleActivity> launcher = new WeakReference<>(null);
    private static boolean packJobRunning;
    private static int gameActivities;
    private boolean working;

    @Override protected void onCreate(Bundle savedState) {
        super.onCreate(savedState);
        launcher = new WeakReference<>(this);
        android.view.Window window=getWindow();
        WindowManager.LayoutParams attr=window.getAttributes();
        attr.layoutInDisplayCutoutMode=android.os.Build.VERSION.SDK_INT>=30
                ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        window.setAttributes(attr);
        if(android.os.Build.VERSION.SDK_INT>=30)window.setDecorFitsSystemWindows(false);
        if(android.os.Build.VERSION.SDK_INT>=29)window.setNavigationBarContrastEnforced(false);
        window.setNavigationBarColor(Color.TRANSPARENT);
        window.setStatusBarColor(Color.TRANSPARENT);
        LinearLayout layout = column();
        layout.setBackgroundColor(Color.TRANSPARENT);
        LinearLayout main = new LinearLayout(this);
        main.setGravity(Gravity.CENTER_VERTICAL);
        main.setPadding(dp(10),dp(4),dp(10),dp(4));
        layout.addView(main, new LinearLayout.LayoutParams(-1, 0, 1));
        RacingFlag flag=new RacingFlag();
        main.addView(brandHeader(flag),new LinearLayout.LayoutParams(0,-1,46));

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);scroll.setVerticalScrollBarEnabled(true);scroll.setFadingEdgeLength(dp(7));scroll.setVerticalFadingEdgeEnabled(true);
        scroll.setVerticalScrollBarEnabled(false);
        LinearLayout.LayoutParams scrollParams = new LinearLayout.LayoutParams(0, -1, 54);
        scrollParams.setMarginStart(dp(12));
        main.addView(scroll, scrollParams);
        Living.Menu controls = new Living.Menu(this);
        scroll.addView(controls, new ScrollView.LayoutParams(-1, -2));
        FrameLayout texture = new FrameLayout(this);
        texture.addView(flag, new FrameLayout.LayoutParams(-1, -1));

        LinearLayout game = panel(null);
        controls.above.addView(game);
        status = label("", 14, TEXT);
        status.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);

        preparation = label("", 12, SUBTLE);

        progress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        progress.setIndeterminate(true);
        progress.setIndeterminateTintList(ColorStateList.valueOf(ACCENT));
        progress.setVisibility(View.GONE);


        LinearLayout actions = new LinearLayout(this);
        play = action("Jouer", true);
        play.setOnClickListener(view -> {
            Uri uri = savedArchive();
            if (uri != null || cachedResourcesPresent()) work(uri, true, true);
        });
        choose = action("Importer l’IPA", false);
        choose.setOnClickListener(view -> pick());
        controls.action(play, dp(11));
        LinearLayout details=column();
        status.setGravity(Gravity.CENTER);
        details.addView(status,new LinearLayout.LayoutParams(-1,-2));
        preparation.setGravity(Gravity.CENTER);details.addView(preparation,new LinearLayout.LayoutParams(-1,-2));
        details.addView(progress,new LinearLayout.LayoutParams(-1,-2));
        actions.setGravity(Gravity.CENTER_VERTICAL);
        actions.addView(choose);
        actions.addView(details);
        layoutColumns(actions,getResources().getConfiguration().screenWidthDp>=620);
        append(game, actions, 5);

        LinearLayout options = panel(null);
        append(controls.above, options, 6);
        frameRateSwitch = setting("120 FPS", FRAME_RATE);
        widescreenSwitch = setting("Plein écran élargi", WIDE);
        try {
            Bundle profile = importProfile();
            if (profile != null && profile.getBoolean("ifuse.hd_experiment"))
                hdSwitch = setting("Pack HD", HD);
            if (hdSwitch != null && profile.getBoolean("ifuse.pack_import"))
                packs = new GraphicsPackStore(getFilesDir(), ARCHIVE_SHA);
        } catch (IOException ignored) { }
        LinearLayout settings = new LinearLayout(this);
        boolean compactSettings = getResources().getConfiguration().screenWidthDp < 650
                || getResources().getConfiguration().fontScale >= 1.35f;
        settings.setOrientation(compactSettings ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
        settings.setBaselineAligned(false);
        for (Switch toggle : new Switch[]{widescreenSwitch, frameRateSwitch, hdSwitch}) {
            if (toggle == null) continue;
            LinearLayout.LayoutParams params = compactSettings
                    ? new LinearLayout.LayoutParams(-1, -2)
                    : new LinearLayout.LayoutParams(0, -2, 1);
            if (settings.getChildCount() > 0) {
                if (compactSettings) params.topMargin = dp(5);
                else params.setMarginStart(dp(7));
            }
            settings.addView(settingTile(toggle, compactSettings), params);
        }
        append(options, settings, 4);
        if (packs != null) {
            LinearLayout pack = panel(null);
            append(controls.below, pack, 6);
            addPackControls(pack);
        }
        texture.addView(layout, new FrameLayout.LayoutParams(-1, -1));
        texture.setOnApplyWindowInsetsListener((v,ins)->{
            // The flag fills the window. Keep stable margins only on interactive content.
            int left=ins.getStableInsetLeft(),right=ins.getStableInsetRight(),vertical=0;
            if(android.os.Build.VERSION.SDK_INT>=30){
                android.graphics.Insets nav=ins.getInsetsIgnoringVisibility(WindowInsets.Type.navigationBars());
                left=nav.left;right=nav.right;
            }
            DisplayCutout hole=ins.getDisplayCutout();
            if(hole!=null){
                left=Math.max(left,hole.getSafeInsetLeft());
                right=Math.max(right,hole.getSafeInsetRight());
                vertical=Math.max(hole.getSafeInsetTop(),hole.getSafeInsetBottom());
            }
            layout.setPadding(left,vertical,right,vertical);
            return ins;
        });
        setContentView(texture);
        immersiveLauncher();
        if (savedState == null && ValueAnimator.areAnimatorsEnabled()) {
            layout.setAlpha(0);
            layout.animate().alpha(1f).setDuration(180).start();
        }
        refreshStatus(null);
        if (packs != null && packs.hasLegacyInstallation()) changePack(null, true);
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private LinearLayout column() {
        LinearLayout column = new LinearLayout(this);
        column.setOrientation(LinearLayout.VERTICAL);
        return column;
    }

    private void append(LinearLayout column, View view, int gap) {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
        params.topMargin = dp(Math.max(1,gap-2));
        column.addView(view, params);
    }

    private void layoutColumns(LinearLayout row, boolean landscape) {
        row.setOrientation(landscape ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
        for (int i = 0; i < row.getChildCount(); i++) {
            LinearLayout.LayoutParams params = landscape
                    ? new LinearLayout.LayoutParams(0, -2, 1)
                    : new LinearLayout.LayoutParams(-1, -2);
            if (i == 1) {
                if (landscape) params.setMarginStart(dp(12));
                else params.topMargin = dp(12);
            }
            row.getChildAt(i).setLayoutParams(params);
        }
    }

    private GradientDrawable shape(int fill, int stroke, int radius) {
        GradientDrawable shape = new GradientDrawable();
        shape.setColor(fill);
        shape.setCornerRadius(dp(radius));

        return shape;
    }

    private LinearLayout panel(String title) {
        LinearLayout card = column();
        card.setPadding(dp(11),dp(4),dp(11),dp(4));

        if(title==null)return card;
        TextView heading = label(title, 16, TEXT);
        heading.setTypeface(Typeface.DEFAULT_BOLD);
        heading.setAccessibilityHeading(true);
        card.addView(heading);
        return card;
    }

    private View brandHeader(RacingFlag flag) {
        LinearLayout hero = column();
        hero.setGravity(Gravity.CENTER_HORIZONTAL);
        hero.setPadding(dp(14), dp(8), dp(14), dp(5));
        FrameLayout panel = new FrameLayout(this);
        living=new Living(this);living.backdrop=flag;
        FrameLayout.LayoutParams area=new FrameLayout.LayoutParams(-1,-1);
        area.topMargin=dp(27);area.bottomMargin=dp(64);
        // Keep the transparent title layer above the track. It has no touch listener.
        panel.addView(living,area);
        panel.addView(hero, new FrameLayout.LayoutParams(-1, -1));
        int logo = getResources().getIdentifier("launcher_logo", "drawable", getPackageName());
        int artwork = getResources().getIdentifier("launcher_artwork", "drawable", getPackageName());
        LinearLayout lockup = column();
        lockup.setGravity(Gravity.CENTER);lockup.setPadding(dp(34),dp(23),dp(34),dp(25));
        hero.addView(lockup, new LinearLayout.LayoutParams(-1, 0, artwork == 0 ? 1 : 0.9f));
        if (logo != 0) {
            ImageView original = new ImageView(this);
            original.setImageResource(logo);
            original.setAdjustViewBounds(true);
            original.setScaleType(ImageView.ScaleType.FIT_CENTER);
            // Fit the opaque mark to the projected infield, not to the full card.
            // Re-evaluate after the subtitle changes the actual viewport height.
            final Living viewport=living;
            View.OnLayoutChangeListener fit=(view,l,t,r,b,ol,ot,or,ob)->{
                int w=viewport.getWidth(),h=viewport.getHeight();
                android.graphics.drawable.Drawable mark=original.getDrawable();
                if(w==0||h==0||original.getWidth()==0||mark==null)return;
                float aspect=(float)mark.getIntrinsicWidth()/Math.max(1,mark.getIntrinsicHeight());
                float natural=Math.min(original.getWidth(),original.getHeight()*aspect);
                if(natural<=0)return;
                float scale=Math.min(1f,Math.min(w*.605f,h*.75f)/natural);
                original.setScaleX(scale);
                original.setScaleY(scale);
                original.setTranslationX(w*.534f-original.getLeft()-lockup.getLeft()-original.getWidth()*.5f);
                original.setTranslationY(viewport.getTop()+h*.456f-original.getTop()-lockup.getTop()-original.getHeight()*.5f);
            };
            original.addOnLayoutChangeListener(fit);
            viewport.addOnLayoutChangeListener(fit);
            original.setContentDescription("Logo original Nitro Kart 3D");
            lockup.addView(original, new LinearLayout.LayoutParams(-1, 0, 1));
        } else {
            TextView title = label("Nitro Kart 3D Recomp", 24, TEXT);
            title.setGravity(Gravity.CENTER);
            title.setTypeface(Typeface.create("sans-serif-condensed", Typeface.BOLD_ITALIC));
            title.setAccessibilityHeading(true);
            lockup.addView(title);
        }
        if (logo != 0) {
            TextView subtitle=label("RECOMP    /    "+buildVersion(),13,GOLD);
        subtitle.setLetterSpacing(.10f);
        subtitle.setGravity(Gravity.START|Gravity.CENTER_VERTICAL);
        subtitle.setTypeface(Typeface.create("sans-serif-medium",Typeface.NORMAL));
        subtitle.setShadowLayer(dp(3),0,dp(1),0xff140d10);
        hero.addView(subtitle,0,new LinearLayout.LayoutParams(-1,-2));
        }
        TextView tech=label("Native ARM64 — Static Recompilation",11,SUBTLE);
        tech.setGravity(Gravity.CENTER);
        append(hero,tech,2);
        View links=information();
        hero.addView(links);
        final View reserve=tech;
        reserve.addOnLayoutChangeListener((v,l,t,r,b,ol,ot,or,ob)->{
            int margin=panel.getHeight()-t+dp(4);
            if(t>0 && margin!=area.bottomMargin && margin+area.topMargin<panel.getHeight())
                living.post(()->{if(area.bottomMargin!=margin){area.bottomMargin=margin;living.setLayoutParams(area);}});
        });
        return panel;
    }

    private final class CarbonBackground extends View {
        private final Paint paint = new Paint();

        CarbonBackground() {
            super(BundleActivity.this);
            setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        }

        @Override protected void onDraw(Canvas canvas) {
            int pitch = dp(5);
            int rows = (getHeight() + pitch - 1) / pitch;
            int columns = (getWidth() + pitch - 1) / pitch;
            canvas.drawColor(0xff181719);
            for (int y = 0; y < rows; y++) {
                for (int x = y % 2; x < columns; x += 2) {
                    paint.setColor((x + y) % 3 == 0 ? 0xff202022 : 0xff1b1a1d);
                    canvas.drawRect(x * pitch, y * pitch, (x + 1) * pitch, (y + 1) * pitch, paint);
                }
            }
        }
    }

    private final class RacingFlag extends View {
        private static final int CELLS = 24;
        private static final int TILE = 40;
        private static final int MESH_COLUMNS = 48;
        private static final int MESH_ROWS = 48;
        private static final int WAVE_MS = 52000;
        private static final long FRAME_DELAY_MS = 33;

        private final Paint fabric = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
        private final Paint veil = new Paint();
        private final Paint shadeControls=new Paint();
        private Bitmap checkers;
        @Override public void onVisibilityAggregated(boolean visible){
            super.onVisibilityAggregated(visible);
            if(!visible)checkers=null;
            else invalidate();
        }
        private final float[] vertices = new float[(MESH_COLUMNS + 1) * (MESH_ROWS + 1) * 2];
        private final int[] lighting = new int[vertices.length / 2];
        private final double[] wave = new double[(MESH_COLUMNS+1)*4];
        private void cacheColumns(){
            for(int column=0;column<=MESH_COLUMNS;column++){
                double u=(float)column/MESH_COLUMNS;
                wave[4*column]=Math.sin(u*6.28);
                wave[4*column+1]=Math.cos(u*6.28);
                wave[4*column+2]=Math.sin(-u*1.6);
                wave[4*column+3]=Math.cos(-u*1.6);
            }
        }
        private float meshWidth;
        private float meshHeight;

        RacingFlag() {
            super(BundleActivity.this);
            setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        }

        private Bitmap createCheckers() {
            int side = CELLS * TILE;
            Bitmap bitmap = Bitmap.createBitmap(side, side, Bitmap.Config.ARGB_8888);
            Canvas canvas = new Canvas(bitmap);
            Paint tile = new Paint();
            canvas.drawColor(0xff302423);
            tile.setColor(0xffad8870);
            for (int y = 0; y < CELLS; y++) {
                for (int x = y % 2; x < CELLS; x += 2) {
                    canvas.drawRect(x * TILE, y * TILE, (x + 1) * TILE, (y + 1) * TILE, tile);
                }
            }
            return bitmap;
        }

        @Override protected void onSizeChanged(int width, int height, int oldWidth, int oldHeight) {
            if (width == 0 || height == 0) return;
            // Extend the mesh beyond the panel so tilting and rippling leave no uncovered edges.
            float side = (float) Math.hypot(width, height) * 1.20f;
            meshWidth = side;
            meshHeight = side;
            cacheColumns();
            shadeControls.setShader(new LinearGradient(0,0,width,0,
                new int[]{0x12130d11,0x23130d11,0xc0110d11,0xd2110d11},
                new float[]{0f,.29f,.54f,1f},Shader.TileMode.CLAMP));
            veil.setShader(new LinearGradient(0, 0, 0, height,
                    new int[]{0x34140d0e, 0x811b1113, 0x751b1214, 0xca160f12},
                    new float[]{0f, .31f, .60f, 1f}, Shader.TileMode.CLAMP));
            // Android 9+ can natively compose two linear gradients in one pass.
            if(android.os.Build.VERSION.SDK_INT>=28){
                veil.setShader(new android.graphics.ComposeShader(veil.getShader(),shadeControls.getShader(),
                        android.graphics.PorterDuff.Mode.SRC_OVER));
            }
        }

        private double heldPhase=1.1;
        private boolean startedWave;
        private long lastWave;
        void settle(){lastWave=0;}
        @Override public void onWindowFocusChanged(boolean focused) {
            super.onWindowFocusChanged(focused);
            if(!focused)settle();
            if (focused) invalidate();
        }

        @Override protected void onDraw(Canvas canvas) {
            int width = getWidth();
            int height = getHeight();
            if (width == 0 || height == 0) return;
            boolean moving = canvas.isHardwareAccelerated() && ValueAnimator.areAnimatorsEnabled()
                    && hasWindowFocus() && getWindowVisibility() == View.VISIBLE && isShown();
            moving &= launcherActive && gameActivities==0;
            if(moving){
                long now=SystemClock.uptimeMillis();
                if(lastWave!=0)heldPhase=(heldPhase+Math.PI*2*(now-lastWave)/WAVE_MS)%(Math.PI*2);
                else if(!startedWave)heldPhase=Math.PI*2*(now%WAVE_MS)/WAVE_MS;
                startedWave=true;lastWave=now;
            }else lastWave=0;
            double phase=heldPhase;

            float left = (width - meshWidth) * .5f;
            float top = (height - meshHeight) * .5f;
            // Angle addition leaves mesh resolution, lighting and the 52 s loop intact.
            int index = 0;
            float tileSize = meshWidth / CELLS;
            for (int row = 0; row <= MESH_ROWS; row++) {
                float v = (float) row / MESH_ROWS;
                double fold = 10*phase + v*2.6, cross = 7*phase + v*6.28;
                double sf=Math.sin(fold), cf=Math.cos(fold), sc=Math.sin(cross), cc=Math.cos(cross);
                for (int column = 0; column <= MESH_COLUMNS; column++) {
                    float u = (float) column / MESH_COLUMNS;
                    int k=column*4;
                    double f=sf*wave[k+1]+cf*wave[k], g=sc*wave[k+3]+cc*wave[k+2];
                    double a=cf*wave[k+1]-sf*wave[k], b=cc*wave[k+3]-sc*wave[k+2];
                    vertices[index*2] = left + u*meshWidth + tileSize*(float)(.10*f);
                    vertices[index*2+1] = top + v*meshHeight + tileSize*(float)(.22*f+.06*g);
                    int shade=(int)(220+20*a+5*b);
                    lighting[index++] = Color.rgb(shade,shade-7,shade-12);
                }
            }
            canvas.drawColor(0xff2b201f);
            int save = canvas.save();
            canvas.rotate(-15f, width * .5f, height * .5f);
            if(checkers==null)checkers=createCheckers(); canvas.drawBitmapMesh(checkers, MESH_COLUMNS, MESH_ROWS, vertices, 0, lighting, 0, fabric);
            canvas.restoreToCount(save);
            canvas.drawRect(0, 0, width, height, veil);
            if(android.os.Build.VERSION.SDK_INT<28)canvas.drawRect(0,0,width,height,shadeControls);
            if (moving && (living==null || !living.running)) postInvalidateDelayed(FRAME_DELAY_MS);
        }
    }

    private Button action(String title, boolean primary) {
        Button button = new Button(this);
        button.setText(title);
        button.setAllCaps(false);
        button.setMinHeight(dp(48));
        button.setMinimumHeight(dp(48));
        button.setMinWidth(dp(48));
        button.setPadding(dp(12), dp(7), dp(12), dp(7));
        button.setTextSize(primary ? 17 : 14);
        button.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        int[][] states = {{-android.R.attr.state_enabled}, {}};
        button.setTextColor(new ColorStateList(states, new int[]{0xffc2aaa4, primary ? INK : GOLD}));
        android.graphics.drawable.StateListDrawable surface = new android.graphics.drawable.StateListDrawable();
        surface.addState(states[0], shape(0xff30262a, BORDER, 12));
        surface.addState(states[1], shape(primary ? ACCENT : 0xff2a2025, primary ? 0 : BORDER, 12));
        button.setBackgroundTintList(null);
        button.setBackground(new RippleDrawable(ColorStateList.valueOf(0x35000000), surface, null));
        button.setStateListAnimator(null);
        return button;
    }

    private View information() {
        LinearLayout links = new LinearLayout(this);
        Button project = action("Dépôt GitHub", false);
        project.setOnClickListener(view -> openProject(REPOSITORY));
        links.addView(project);
        Button credits = action("Crédits et licences", false);
        credits.setOnClickListener(view -> new android.app.AlertDialog.Builder(this)
                .setTitle("Crédits et licences")
                .setMessage("Nitro Kart 3D Recomp est un projet indépendant. La couche de compatibilité "
                        + "inclut des adaptations de touchHLE sous MPL 2.0. Les crédits des ressources HD "
                        + "accompagnent chaque pack.")
                .setNeutralButton("touchHLE", (dialog, which) ->
                        openProject("https://github.com/touchHLE/touchHLE#license"))
                .setPositiveButton("Fermer", null)
                .show());
        project.setTextSize(12);
        credits.setTextSize(12);
        links.addView(credits);
        links.setBaselineAligned(false);
        boolean sideBySide = getResources().getConfiguration().fontScale < 1.35f;
        layoutColumns(links, sideBySide);
        if (sideBySide) {
            project.getLayoutParams().height = ViewGroup.LayoutParams.MATCH_PARENT;
            credits.getLayoutParams().height = ViewGroup.LayoutParams.MATCH_PARENT;
        }
        return links;
    }

    private void openProject(String url) {
        try {
            startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
        } catch (ActivityNotFoundException failure) {
            Toast.makeText(this, "Aucun navigateur disponible.", Toast.LENGTH_SHORT).show();
        }
    }

    private TextView label(String text, int size, int color) {
        TextView view = new TextView(this);
        view.setText(text);
        view.setTextSize(size);
        view.setTextColor(color);
        return view;
    }

    private View settingTile(Switch toggle, boolean compact) {
        LinearLayout tile = new LinearLayout(this);
        tile.setOrientation(compact ? LinearLayout.HORIZONTAL : LinearLayout.VERTICAL);
        tile.setGravity(Gravity.CENTER);
        tile.setPadding(dp(6),0,dp(6),0);
        tile.setBackground(new RippleDrawable(ColorStateList.valueOf(0x26ffc575),
                null, null));
        tile.setOnClickListener(view -> {
            if (toggle.isEnabled()) toggle.performClick();
        });
        tile.setFocusable(false);
        tile.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);

        String name = toggle.getText().toString();
        TextView title = label(name, 13, TEXT);
        title.setGravity(compact ? Gravity.START | Gravity.CENTER_VERTICAL : Gravity.CENTER);
        title.setIncludeFontPadding(false);
        title.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        tile.addView(title, compact
                ? new LinearLayout.LayoutParams(0, -2, 1)
                : new LinearLayout.LayoutParams(-1, -2));

        toggle.setText(null);
        toggle.setContentDescription(name);
        toggle.setPadding(0, 0, 0, 0);
        toggle.setMinWidth(dp(48));
        tile.addView(toggle, new LinearLayout.LayoutParams(-2, dp(48)));
        return tile;
    }

    private Switch setting(String title, String key) {
        SharedPreferences preferences = launcherPreferences(this);
        Switch view = new Switch(this);
        view.setText(title);
        view.setTextColor(TEXT);
        view.setTextSize(14);
        view.setMinHeight(dp(48));
        view.setThumbTintList(new ColorStateList(
                new int[][]{{-android.R.attr.state_enabled}, {android.R.attr.state_checked}, {}},
                new int[]{0xff806d74, ACCENT, 0xffb59da5}));
        view.setTrackTintList(new ColorStateList(
                new int[][]{{-android.R.attr.state_enabled}, {android.R.attr.state_checked}, {}},
                new int[]{0xff4b3c44, 0xff6e422b, 0xff54434a}));
        if (WIDE.equals(key) && !supportsWidescreen()) {
            view.setText(title + " · Indisponible");
            view.setEnabled(false);
            return view;
        }
        view.setChecked(preferences.getBoolean(key, false));
        view.setOnCheckedChangeListener((button, checked) -> {
            if (preferences.getBoolean(key, false) != checked)
                preferences.edit().putBoolean(key, checked).apply();
        });
        return view;
    }

    private boolean launcherActive;
    private void immersiveLauncher(){
        android.view.Window window=getWindow();
        if(android.os.Build.VERSION.SDK_INT>=30){
            android.view.WindowInsetsController bars=window.getInsetsController();
            if(bars!=null){
                bars.setSystemBarsBehavior(android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                bars.hide(WindowInsets.Type.systemBars());
            }
        }else{
            window.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                    |View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN|View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                    |View.SYSTEM_UI_FLAG_FULLSCREEN|View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                    |View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        }
    }
    @Override public void onWindowFocusChanged(boolean focus){
        super.onWindowFocusChanged(focus);
        if(focus && launcherActive)immersiveLauncher();
    }
    private void launcherActive(boolean active){
        launcherActive=active;
        if(living!=null){
            if(!active)((RacingFlag)living.backdrop).settle();
            living.foreground(active);
        }
    }
    @Override protected void onPause(){
        launcherActive(false);
        super.onPause();
    }
    @Override protected void onResume() {
        super.onResume();
        releaseLaunchCover();
        immersiveLauncher();
        launcherActive(true);
        SharedPreferences preferences = launcherPreferences(this);
        frameRateSwitch.setChecked(preferences.getBoolean(FRAME_RATE, false));
        if (widescreenSwitch.isEnabled())
            widescreenSwitch.setChecked(preferences.getBoolean(WIDE, false));
        if (hdSwitch != null) hdSwitch.setChecked(preferences.getBoolean(HD, false));
        refreshPackControls();
    }

    @Override protected void onDestroy() {
        releaseLaunchCover();
        if (launcher.get() == this) launcher.clear();
        super.onDestroy();
    }

    private void addPackControls(LinearLayout layout) {
        packLabel = label("", 15, TEXT);
        append(layout, packLabel, 2);
        packCompatibility = label("", 13, SUBTLE);
        layout.addView(packCompatibility);
        packStatus = label("", 13, SUBTLE);
        packStatus.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        packStatus.setVisibility(View.GONE);
        layout.addView(packStatus);
        LinearLayout actions = new LinearLayout(this);
        packImport = action("Importer le ZIP", false);
        packImport.setOnClickListener(view -> pickPack());
        packRemoval = action("Supprimer", false);
        packRemoval.setContentDescription("Supprimer le pack HD");
        packRemoval.setOnClickListener(view -> new android.app.AlertDialog.Builder(this)
                .setMessage("Supprimer ce pack graphique ?")
                .setNegativeButton("Annuler", null)
                .setPositiveButton("Supprimer", (dialog, button) -> changePack(null, false))
                .show());
        actions.addView(packImport);
        actions.addView(packRemoval);
        layoutColumns(actions, true);
        append(layout, actions, 12);
    }

    private void showPackStatus(String message) {
        if (packStatus == null) return;
        packStatus.setText(message);
        packStatus.setVisibility(View.VISIBLE);
    }

    private void refreshPackControls() {
        if (packs == null) return;
        boolean busy = working || packJobRunning || gameActivities != 0;
        GraphicsPackStore.Installed installed = packs.active(GraphicsPackStore.Slot.UNIFIED);
        boolean legacy = installed == null && packs.hasLegacyInstallation();
        boolean any = installed != null || legacy;
        packLabel.setText(installed != null ? installed.name + " · " + installed.version.replace("-rc", " · révision ")
                : legacy ? "Installation antérieure" : "Aucun pack installé");
        packCompatibility.setText(installed != null ? "Compatibilité validée · IPA 1.7.7"
                : legacy ? "Migration requise" : "Format accepté · ZIP unifié 2.0");
        packCompatibility.setTextColor(installed != null ? GOLD : SUBTLE);
        packImport.setText(any ? "Mettre à jour le pack" : "Importer le ZIP");
        packImport.setEnabled(!busy);
        packRemoval.setEnabled(!busy && any);
        hdSwitch.setEnabled(any && !busy);
    }

    private boolean supportsWidescreen() {
        try {
            Bundle profile = importProfile();
            return profile != null && profile.getBoolean("ifuse.wide_screen");
        } catch (IOException failure) {
            return false;
        }
    }

    private String buildVersion() {
        try {
            return getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
        } catch (PackageManager.NameNotFoundException failure) {
            return "inconnue";
        }
    }

    private Uri savedArchive() {
        String saved = getPreferences(MODE_PRIVATE).getString("bundleUri", null);
        if (saved == null) return null;
        Uri uri = Uri.parse(saved);
        return hasReadGrant(uri) ? uri : null;
    }

    private void refreshStatus(String message) {
        boolean imported = savedArchive() != null || cachedResourcesPresent();
        choose.setText(imported ? "Remplacer l’IPA" : "Importer l’IPA");
        boolean busy = working || packJobRunning || gameActivities != 0;
        choose.setEnabled(!busy);
        if(living!=null)living.enable(imported && gameActivities==0);play.setEnabled(imported && !busy);
        status.setText(message != null ? message : imported ? "IPA 1.7.7 importé" : "IPA 1.7.7 requis");
        preparation.setText(working ? "Préparation des ressources locales"
                : cachedResourcesPresent() ? "Ressources locales disponibles"
                : imported ? "Ressources vérifiées au lancement" : "Sélectionnez votre IPA personnel.");
        progress.setVisibility(working ? View.VISIBLE : View.GONE);
        refreshPackControls();
    }

    private boolean cachedResourcesPresent() {
        return new File(getFilesDir(), METADATA).length() == METADATA_BYTES
                && new File(getFilesDir(), VFS).length() == VFS_BYTES
                && new File(getFilesDir(), MOVIE).length() == MOVIE_BYTES;
    }

    private boolean hasReadGrant(Uri uri) {
        for (UriPermission grant : getContentResolver().getPersistedUriPermissions()) {
            if (grant.isReadPermission() && grant.getUri().equals(uri)) return true;
        }
        return false;
    }

    private void pick() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*");
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        startActivityForResult(intent, PICK_ARCHIVE);
    }

    private void pickPack() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("*/*");
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        startActivityForResult(intent, PICK_PACK);
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (request != PICK_ARCHIVE && request != PICK_PACK) return;
        Uri uri = data.getData();
        Log.i("IFuseBundle", "document result request=" + request + " scheme=" + uri.getScheme()
                + " readGrant=" + ((data.getFlags() & Intent.FLAG_GRANT_READ_URI_PERMISSION) != 0));
        if (!"content".equals(uri.getScheme())) {
            status.setText("Le fichier doit être sélectionné dans le sélecteur Android.");
            return;
        }
        if (request == PICK_ARCHIVE) {
            work(uri, false, false);
        } else {
            changePack(uri, false);
        }
    }

    private void changePack(Uri uri, boolean migrate) {
        if (packs == null || working || packJobRunning || gameActivities != 0) return;
        packJobRunning = true;
        String progress = migrate ? "Migration des ressources installées…"
                : uri == null ? "Suppression du pack…" : "Ouverture du ZIP…";
        refreshStatus(null);
        showPackStatus(progress);
        new Thread(() -> {
            String message;
            try {
                if (migrate) {
                    packs.migrateLegacy();
                    message = "Ressources installées migrées.";
                } else if (uri == null) {
                    packs.removePack();
                    message = "Pack supprimé.";
                } else {
                    installPack(uri);
                    message = "Pack installé.";
                }
            } catch (IOException | SecurityException | IllegalArgumentException failure) {
                Log.w("IFuseBundle", "graphics pack operation failed", failure);
                message = failure instanceof IOException && failure.getMessage() != null
                        && !failure.getMessage().contains("/") && !failure.getMessage().contains("\\")
                        ? failure.getMessage() : "ZIP inaccessible ou invalide.";
            }
            String result = message;
            runOnUiThread(() -> {
                packJobRunning = false;
                BundleActivity current = launcher.get();
                if (current != null && !current.isFinishing()) {
                    current.refreshStatus(null);
                    current.showPackStatus(result);
                }
            });
        }, "graphics-pack-import").start();
    }

    private GraphicsPackStore.Installed installPack(Uri uri) throws IOException {
        Files.deleteIfExists(new File(getCacheDir(), "graphics-pack-import.zip").toPath());
        Log.i("IFuseBundle", "opening selected unified graphics document");
        try (InputStream stream = getContentResolver().openInputStream(uri)) {
            if (stream == null) throw new IOException("Impossible d’ouvrir le ZIP sélectionné.");
            return installStreamedPack(stream);
        }
    }

    private void packProgress(String message) {
        runOnUiThread(() -> {
            BundleActivity current = launcher.get();
            if (current != null && !current.isFinishing() && packJobRunning) {
                current.showPackStatus(message);
            }
        });
    }

    private GraphicsPackStore.Installed installStreamedPack(InputStream input)
            throws IOException {
        File directory = getCacheDir();
        // Remove an abandoned spool from a prior process before using the single import slot.
        File spool = new File(directory, "graphics-pack-import.zip");
        long limit = Math.min(GraphicsPackStore.MAX_ARCHIVE, directory.getUsableSpace() - (32L << 20));
        try {
            packProgress("Lecture du ZIP sélectionné…");
            try (FileOutputStream output = new FileOutputStream(spool)) {
                byte[] buffer = new byte[64 * 1024];
                long copied = 0;
                long nextUpdate = 1024 * 1024;
                for (int n; (n = input.read(buffer)) != -1; ) {
                    limit -= n;
                    if (limit < 0) throw new IOException("ZIP trop volumineux ou espace libre insuffisant.");
                    output.write(buffer, 0, n);
                    copied += n;
                    if (copied >= nextUpdate) {
                        packProgress("Lecture du ZIP · " + (copied / (1024 * 1024)) + " Mio");
                        nextUpdate = copied + 1024 * 1024;
                    }
                }
            }
            Log.i("IFuseBundle", "document copied to bounded temporary archive, validating manifest");
            packProgress("Validation du manifeste…");
            return packs.install(spool, GraphicsPackStore.Slot.UNIFIED, (done, total) ->
                    packProgress("Installation du pack · " + done + " / " + total + " fichiers"));
        } finally {
            try { Files.deleteIfExists(spool.toPath()); } catch (IOException ignored) { }
        }
    }

    private void work(Uri uri, boolean reuse, boolean launch) {
        if (working || packJobRunning || gameActivities != 0) return;
        working = true;
        refreshStatus(reuse ? "Vérification des ressources…" : "Vérification de l’archive…");
        new Thread(() -> {
            try {
                File metadata = new File(getFilesDir(), METADATA);
                boolean verified = false;
                if (uri == null) {
                    if (!cachedResourcesPresent() || !matchesFile(metadata, METADATA_SHA)
                            || !matchesFile(new File(getFilesDir(), VFS), VFS_SHA)
                            || !matchesFile(new File(getFilesDir(), MOVIE), MOVIE_SHA))
                        throw new IOException("cached resources failed verification");
                    Log.i("IFuseBundle", "cached resources verified without document grant");
                } else if (reuse && metadata.length() == METADATA_BYTES
                        && matches(Files.readAllBytes(metadata.toPath()), METADATA_SHA)) {
                    try (ParcelFileDescriptor descriptor = getContentResolver().openFileDescriptor(uri, "r")) {
                        if (descriptor == null) throw new IOException("missing document");
                    }
                    Log.i("IFuseBundle", "persisted document grant and verified metadata reopened");
                } else {
                    verifyArchive(uri);
                    verified = true;
                    writeMetadata(metadata, readMetadata(uri));
                }
                Bundle profile = importProfile();
                boolean movie = profile != null && profile.getBoolean("ifuse.import_movie");
                if (profile != null && profile.getBoolean("ifuse.import_vfs")) {
                    File target = new File(getFilesDir(), VFS);
                    if (target.length() != VFS_BYTES || !matchesFile(target, VFS_SHA)) {
                        if (!verified) verifyArchive(uri);
                        verified = true;
                        importAsset(uri, VFS, VFS_BYTES, VFS_SHA, target);
                        Log.i("IFuseBundle", "data.vfs imported and verified size=" + target.length());
                    } else {
                        Log.i("IFuseBundle", "data.vfs already verified size=" + target.length());
                    }
                }
                if (movie) {
                    File target = new File(getFilesDir(), MOVIE);
                    if (target.length() != MOVIE_BYTES || !matchesFile(target, MOVIE_SHA)) {
                        if (!verified) verifyArchive(uri);
                        importAsset(uri, MOVIE, MOVIE_BYTES, MOVIE_SHA, target);
                    }
                    Log.i("IFuseBundle", "original intro movie verified size=" + target.length());
                }
                if (!reuse) {
                    getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    if (!getPreferences(MODE_PRIVATE).edit().putString("bundleUri", uri.toString()).commit())
                        throw new IOException("document preference not written");
                }
                runOnUiThread(() -> {
                    if (isFinishing() || isDestroyed()) return;
                    working = false;
                    refreshStatus(null);
                    if (launch) {
                        SharedPreferences preferences = launcherPreferences(this);
                        Intent intent = new Intent(this, movie ? MovieActivity.class : NativeActivity.class);
                        intent.putExtra(FRAME_RATE, preferences.getBoolean(FRAME_RATE, false));
                        intent.putExtra(WIDE, preferences.getBoolean(WIDE, false));
                        launcherActive(false);
                        holdLauncher();
                        try { startActivity(intent); }
                        catch(ActivityNotFoundException | SecurityException unavailable){
                            releaseLaunchCover();launcherActive(true);
                            Log.w("IFuseBundle","Cannot open game activity",unavailable);
                        }
                    }
                });
            } catch (IOException | SecurityException failure) {
                Log.w("IFuseBundle", "local import failed: " + failure.getClass().getSimpleName());
                runOnUiThread(() -> {
                    if (isFinishing() || isDestroyed()) return;
                    working = false;
                    refreshStatus("Archive inaccessible ou différente de l’IPA attendu.");
                });
            }
        }, "bundle-import").start();
    }

    private Bundle importProfile() throws IOException {
        try {
            return getPackageManager().getActivityInfo(getComponentName(), PackageManager.GET_META_DATA).metaData;
        } catch (PackageManager.NameNotFoundException failure) {
            throw new IOException("activity metadata", failure);
        }
    }

    private static boolean matchesFile(File file, String expected) throws IOException {
        MessageDigest hash = digest();
        try (InputStream source = Files.newInputStream(file.toPath())) {
            byte[] buffer = new byte[65536];
            for (int count; (count = source.read(buffer)) != -1; ) hash.update(buffer, 0, count);
        }
        return matchesDigest(hash.digest(), expected);
    }

    private void importAsset(Uri uri, String name, long expectedSize, String expectedSha, File target) throws IOException {
        try (ZipInputStream archive = new ZipInputStream(open(uri))) {
            for (ZipEntry entry; (entry = archive.getNextEntry()) != null; ) {
                if (!name.equals(entry.getName())) continue;
                AtomicFile file = new AtomicFile(target);
                FileOutputStream out = file.startWrite();
                try {
                    MessageDigest hash = digest();
                    byte[] buffer = new byte[65536];
                    long total = 0;
                    for (int count; (count = archive.read(buffer)) != -1; ) {
                        total += count;
                        if (total > expectedSize) throw new IOException("oversize bundle asset");
                        hash.update(buffer, 0, count);
                        out.write(buffer, 0, count);
                    }
                    if (total != expectedSize || !matchesDigest(hash.digest(), expectedSha)) {
                        throw new IOException("bundle asset mismatch");
                    }
                    file.finishWrite(out);
                    return;
                } catch (IOException failure) {
                    file.failWrite(out);
                    throw failure;
                }
            }
        }
        throw new IOException("missing bundle asset: " + name);
    }

    private InputStream open(Uri uri) throws IOException {
        InputStream source = getContentResolver().openInputStream(uri);
        if (source == null) throw new IOException("no document stream");
        return source;
    }

    private static MessageDigest digest() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException failure) {
            throw new IllegalStateException(failure);
        }
    }

    private static boolean matches(byte[] bytes, String expected) {
        return matchesDigest(digest().digest(bytes), expected);
    }

    private static boolean matchesDigest(byte[] hash, String expected) {
        byte[] reference = new byte[hash.length];
        for (int i = 0; i < reference.length; i++)
            reference[i] = (byte) Integer.parseInt(expected.substring(i * 2, i * 2 + 2), 16);
        return MessageDigest.isEqual(hash, reference);
    }

    private void verifyArchive(Uri uri) throws IOException {
        MessageDigest sha = digest();
        long total = 0;
        try (InputStream source = open(uri)) {
            byte[] buffer = new byte[65536];
            for (int read; (read = source.read(buffer)) != -1; ) {
                total += read;
                if (total > ARCHIVE_BYTES) throw new IOException("unexpected archive size");
                sha.update(buffer, 0, read);
            }
        }
        if (total != ARCHIVE_BYTES || !matchesDigest(sha.digest(), ARCHIVE_SHA))
            throw new IOException("unexpected archive identity");
    }

    private byte[] readMetadata(Uri uri) throws IOException {
        try (ZipInputStream archive = new ZipInputStream(open(uri))) {
            for (ZipEntry entry; (entry = archive.getNextEntry()) != null; ) {
                if (!METADATA.equals(entry.getName())) continue;
                ByteArrayOutputStream result = new ByteArrayOutputStream(METADATA_BYTES);
                byte[] buffer = new byte[METADATA_BYTES];
                for (int read; (read = archive.read(buffer)) != -1; ) {
                    if (result.size() + read > METADATA_BYTES) throw new IOException("oversize metadata");
                    result.write(buffer, 0, read);
                }
                byte[] bytes = result.toByteArray();
                if (bytes.length != METADATA_BYTES || !matches(bytes, METADATA_SHA))
                    throw new IOException("metadata mismatch");
                return bytes;
            }
        }
        throw new IOException("missing bundle metadata");
    }

    private static void writeMetadata(File target, byte[] bytes) throws IOException {
        File parent = target.getParentFile();
        if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("bundle directory unavailable");
        AtomicFile file = new AtomicFile(target);
        FileOutputStream out = file.startWrite();
        try {
            out.write(bytes);
            file.finishWrite(out);
        } catch (IOException failure) {
            file.failWrite(out);
            throw failure;
        }
    }

    public static final class MovieActivity extends NativeActivity {
        private FrameLayout movieLayer;
        private VideoView movieView;
        private int movieWidth, movieHeight;
        private int playbackResult;
        private boolean movieGesture;

        public boolean wantsHighFrameRate() {
            return launcherPreferences(this).getBoolean(FRAME_RATE,
                    getIntent().getBooleanExtra(FRAME_RATE, false));
        }

        public boolean wantsWidescreen() {
            return launcherPreferences(this).getBoolean(WIDE,
                    getIntent().getBooleanExtra(WIDE, false));
        }

        public boolean wantsHdPack() {
            return launcherPreferences(this).getBoolean(HD, false)
                    && (!managedGraphicsPacks() || graphicsPackRoot(false) != null || graphicsPackRoot(true) != null);
        }

        public boolean managedGraphicsPacks() {
            try {
                Bundle profile = getPackageManager().getActivityInfo(
                        new android.content.ComponentName(this, BundleActivity.class),
                        PackageManager.GET_META_DATA).metaData;
                return profile != null && profile.getBoolean("ifuse.pack_import");
            } catch (PackageManager.NameNotFoundException failure) {
                return false;
            }
        }

        public String graphicsPackRoot(boolean models) {
            if (!launcherPreferences(this).getBoolean(HD, false)) return null;
            GraphicsPackStore.Installed installed = new GraphicsPackStore(getFilesDir(), ARCHIVE_SHA)
                    .activeForLaunch(models);
            return installed == null ? null : installed.directory.getAbsolutePath();
        }

        public int displayRotation() {
            return getWindowManager().getDefaultDisplay().getRotation();
        }

        public long gameSurfaceInsets() {
            WindowInsets insets = getWindow().getDecorView().getRootWindowInsets();
            if (insets == null || Build.VERSION.SDK_INT < 30 || insets.getDisplayCutout() == null) return 0;
            // A camera hole is local; only a curved physical edge covers a whole side.
            Insets edges = insets.getDisplayCutout().getWaterfallInsets();
            return Math.min(edges.left, 0xffffL) | (Math.min(edges.top, 0xffffL) << 16)
                    | (Math.min(edges.right, 0xffffL) << 32) | (Math.min(edges.bottom, 0xffffL) << 48);
        }

        public int[] gameHudCutouts() {
            View decor = getWindow().getDecorView();
            WindowInsets insets = decor.getRootWindowInsets();
            if (insets == null) return null;
            DisplayCutout cutout = insets.getDisplayCutout();
            if (cutout == null) return new int[]{0};
            List<Rect> bounds = cutout.getBoundingRects();
            int[] result = new int[1 + 4 * bounds.size()];
            result[0] = Build.VERSION.SDK_INT >= 30 ? cutout.getWaterfallInsets().left : 0;
            for (int i = 0; i < bounds.size(); ++i) {
                Rect rect = bounds.get(i);
                result[1 + 4*i] = rect.left;
                result[2 + 4*i] = rect.top;
                result[3 + 4*i] = rect.right;
                result[4 + 4*i] = rect.bottom;
            }
            return result;
        }

        @Override protected void onCreate(Bundle state) {
            ++gameActivities;
            super.onCreate(state);
            applyDisplayPreferences();
        }

        // Called on the activity's main looper when the original menu accepts
        // new values. The native renderer must apply its own geometry/timer
        // changes at a safe frame boundary before using this entry point.
        public boolean saveGraphicsPreferences(boolean widescreen, boolean highFrameRate) {
            if (!launcherPreferences(this).edit().putBoolean(WIDE, widescreen)
                    .putBoolean(FRAME_RATE, highFrameRate).commit()) return false;
            if (!widescreen) {
                View decor = getWindow().getDecorView();
                decor.setSystemUiVisibility(decor.getSystemUiVisibility() & ~wideSystemUiFlags());
            }
            applyDisplayPreferences();
            return true;
        }

        private void applyDisplayPreferences() {
            int requested = wantsHighFrameRate() ? 120 : 60;
            Display display = getWindowManager().getDefaultDisplay();
            Display.Mode active = display.getMode();
            Display.Mode best = active;
            for (Display.Mode mode : display.getSupportedModes()) {
                if (mode.getPhysicalWidth() != active.getPhysicalWidth()
                        || mode.getPhysicalHeight() != active.getPhysicalHeight()) continue;
                if (Math.abs(mode.getRefreshRate() - requested) < Math.abs(best.getRefreshRate() - requested)) best = mode;
            }
            WindowManager.LayoutParams window = getWindow().getAttributes();
            window.preferredDisplayModeId = best.getModeId();
            window.layoutInDisplayCutoutMode = Build.VERSION.SDK_INT >= 30
                    ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                    : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(window);
            updateWideSystemBars();
        }

        @Override public void onWindowFocusChanged(boolean focused) {
            super.onWindowFocusChanged(focused);
            if (focused) updateWideSystemBars();
        }

        private void updateWideSystemBars() {
            if (!wantsWidescreen()) return;
            View decor = getWindow().getDecorView();
            decor.setSystemUiVisibility(decor.getSystemUiVisibility() | wideSystemUiFlags());
        }

        private int wideSystemUiFlags() {
            return View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION;
        }

        // Called from the native activity's main looper.
        public boolean playOriginalMovie(String path, int scalingMode, int guestBackgroundColor) {
            File movie = new File(getFilesDir(), MOVIE);
            if (movieView != null || playbackResult != 0 || scalingMode != 2 ||
                !movie.getAbsolutePath().equals(path) || !movie.isFile()) return false;
            FrameLayout layer = new FrameLayout(this);
            VideoView video = new VideoView(this);
            movieLayer = layer;
            movieView = video;
            layer.setBackgroundColor(Color.BLACK);
            // NativeActivity takes the window surface for EGL, so the movie needs a surface above it.
            video.setZOrderOnTop(true);
            layer.addView(video, new FrameLayout.LayoutParams(-1, -1, Gravity.CENTER));
            addContentView(layer, new FrameLayout.LayoutParams(-1, -1));
            layer.addOnLayoutChangeListener((view, left, top, right, bottom, oldLeft, oldTop, oldRight, oldBottom) ->
                    resizeOriginalMovie(layer, video));
            layer.setOnApplyWindowInsetsListener((view, insets) -> {
                view.post(() -> resizeOriginalMovie(layer, video));
                return insets;
            });
            video.setOnPreparedListener(player -> {
                if (movieView != video) return;
                movieWidth = player.getVideoWidth();
                movieHeight = player.getVideoHeight();
                resizeOriginalMovie(layer, video);
                Log.i("IFuseBundle", "original movie playing " + movieWidth + "x" + movieHeight + " durationMs=" + player.getDuration());
            });
            video.setOnCompletionListener(player -> finishMovie(video, 1, "completion"));
            video.setOnInfoListener((player, what, extra) -> {
                if (movieView == video && what == MediaPlayer.MEDIA_INFO_VIDEO_RENDERING_START) {
                    Log.i("IFuseBundle", "original movie first decoded frame presented");
                }
                return false;
            });
            video.setOnErrorListener((player, what, extra) -> {
                if (movieView != video) return true;
                Log.e("IFuseBundle", "original movie decoding failed: " + what + "/" + extra);
                finishMovie(video, 2, "error");
                return true;
            });
            video.setVideoPath(path);
            video.start();
            return true;
        }

        private void resizeOriginalMovie(FrameLayout layer, VideoView video) {
            if (movieView != video || movieWidth <= 0 || movieHeight <= 0) return;
            long safe = gameSurfaceInsets();
            int left = (int) (safe & 0xffff), top = (int) ((safe >>> 16) & 0xffff);
            int width = layer.getWidth() - left - (int) ((safe >>> 32) & 0xffff);
            int height = layer.getHeight() - top - (int) (safe >>> 48);
            if (width <= 0 || height <= 0) return;
            double scale = Math.min((double) width / movieWidth, (double) height / movieHeight);
            int targetWidth = Math.max(1, (int) Math.round(movieWidth * scale));
            int targetHeight = Math.max(1, (int) Math.round(movieHeight * scale));
            FrameLayout.LayoutParams params = (FrameLayout.LayoutParams) video.getLayoutParams();
            int x = left + (width - targetWidth) / 2;
            int y = top + (height - targetHeight) / 2;
            if (params.width == targetWidth && params.height == targetHeight &&
                    params.leftMargin == x && params.topMargin == y && params.gravity == (Gravity.LEFT | Gravity.TOP)) return;
            params = new FrameLayout.LayoutParams(targetWidth, targetHeight, Gravity.LEFT | Gravity.TOP);
            params.leftMargin = x;
            params.topMargin = y;
            video.setLayoutParams(params);
        }

        public int takeOriginalMovieResult() {
            int result = playbackResult;
            playbackResult = 0;
            return result;
        }

        public void stopOriginalMovie() {
            finishMovie(movieView, 1, "guest-stop");
        }

        public boolean skipOriginalMovie() {
            return finishMovie(movieView, 1, "touch");
        }

        @Override public boolean dispatchTouchEvent(MotionEvent event) {
            int action = event.getActionMasked();
            if (action == MotionEvent.ACTION_DOWN) movieGesture = skipOriginalMovie();
            if (!movieGesture) return super.dispatchTouchEvent(event);
            if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) movieGesture = false;
            return true;
        }

        private boolean finishMovie(VideoView video, int result, String cause) {
            if (video == null || video != movieView) return false;
            FrameLayout layer = movieLayer;
            movieView = null;
            movieLayer = null;
            movieWidth = movieHeight = 0;
            video.setOnPreparedListener(null);
            video.setOnCompletionListener(null);
            video.setOnInfoListener(null);
            video.setOnErrorListener(null);
            try {
                video.stopPlayback();
            } catch (IllegalStateException preparing) {
                // Removing the surface also releases a player that is still preparing.
                Log.i("IFuseBundle", "original movie released by surface teardown");
            } finally {
                if (layer.getParent() instanceof ViewGroup) ((ViewGroup) layer.getParent()).removeView(layer);
            }
            playbackResult = result;
            Log.i("IFuseBundle", "original movie result=" + result + " cause=" + cause);
            return true;
        }

        // VideoView owns focus during the introduction. Fuse asks for game audio
        // only when the original AudioQueue starts. All callbacks run on the main looper.
        private android.media.AudioFocusRequest gameRequest;
        private boolean resumed, gameSound, granted;
        private int focusSerial;
        private void acquireSound(){
            if(!resumed || gameRequest!=null || !gameSound)return;
            final int serial=++focusSerial;
            android.media.AudioManager manager=getSystemService(android.media.AudioManager.class);
            gameRequest=new android.media.AudioFocusRequest.Builder(android.media.AudioManager.AUDIOFOCUS_GAIN)
                    .setAudioAttributes(new android.media.AudioAttributes.Builder()
                            .setUsage(android.media.AudioAttributes.USAGE_GAME)
                            .setContentType(android.media.AudioAttributes.CONTENT_TYPE_MUSIC).build())
                    .setAcceptsDelayedFocusGain(true).setWillPauseWhenDucked(false)
                    .setOnAudioFocusChangeListener(change->{
                        // Leave system ducking to Android. A duck request cannot undo an exclusive loss.
                        if(serial==focusSerial && resumed && change!=android.media.AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK)
                            granted=change==android.media.AudioManager.AUDIOFOCUS_GAIN;
                    },new android.os.Handler(getMainLooper())).build();
            granted=manager.requestAudioFocus(gameRequest)==android.media.AudioManager.AUDIOFOCUS_REQUEST_GRANTED;
        }
        public boolean gameAudioAllowed(){
            if(!gameSound){gameSound=true;acquireSound();}
            return resumed && granted;
        }
        @Override protected void onPause() {
            resumed=granted=false;
            ++focusSerial;
            if (movieView != null) movieView.pause();
            super.onPause();
            if(gameRequest!=null){
                getSystemService(android.media.AudioManager.class).abandonAudioFocusRequest(gameRequest);
                gameRequest=null;
            }
        }

        @Override protected void onResume() {
            super.onResume();
            resumed=true;
            if (movieView != null) movieView.start();
            else acquireSound();
        }

        @Override protected void onDestroy() {
            finishMovie(movieView, 0, "destroy");
            super.onDestroy();
            --gameActivities;
            BundleActivity current = launcher.get();
            if (current != null && !current.isFinishing()) current.refreshStatus(null);
        }
    }
}
