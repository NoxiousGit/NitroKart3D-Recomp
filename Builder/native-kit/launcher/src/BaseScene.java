package org.nitrokart3d.recomp;
import android.animation.ValueAnimator;
import android.app.ActivityManager;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.os.SystemClock;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.View;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.security.MessageDigest;
import java.util.Random;

abstract class BaseScene {
    final Random rnd=new Random();
    final Paint p=new Paint(Paint.ANTI_ALIAS_FLAG|Paint.FILTER_BITMAP_FLAG);
    final RectF dst=new RectF();
    final Rect src=new Rect();
    Bitmap[] art;
    float time,w,h;
    boolean lite;
    static float limit(float x,float lo,float hi){return Math.max(lo,Math.min(hi,x));}
    static float sin(double a){return (float)Math.sin(a);}
    static float cos(double a){return (float)Math.cos(a);}
    float range(float a,float b){return a+(b-a)*rnd.nextFloat();}
    void prepare(File base,File cache)throws Exception{}
    boolean gravity(){return false;}
    abstract void reset();
    abstract void remember();
    abstract void mix(float f);
    abstract void restore();
    abstract void tick(float dt,float tilt);
    abstract void draw(Canvas c);
    abstract boolean down(int id,float x,float y,long ms);
    void drag(int id,float x,float y,long ms,boolean up){}
    boolean held(){return false;}
    void release(){}
    void sprite(Canvas c,int k,float x,float y,float width,float height){
        dst.set(x-width/2,y-height/2,x+width/2,y+height/2);
        p.setColor(-1);c.drawBitmap(art[k],null,dst,p);
    }
    void part(Canvas c,int k,int x,int y,int a,int b,float cx,float cy,float s){
        src.set(x,y,x+a,y+b);
        dst.set(cx-a*s/2,cy-b*s/2,cx+a*s/2,cy+b*s/2);
        p.setColor(-1);c.drawBitmap(art[k],src,dst,p);
    }
    void oval(Canvas c,float x,float y,float a,float b,int color){
        p.setColor(color);c.drawOval(x-a,y-b,x+a,y+b,p);
    }
    void line(Canvas c,float x,float y,float a,float b,float stroke,int color){
        p.setColor(color);p.setStrokeWidth(stroke);p.setStrokeCap(Paint.Cap.ROUND);c.drawLine(x,y,a,b,p);
    }
}

