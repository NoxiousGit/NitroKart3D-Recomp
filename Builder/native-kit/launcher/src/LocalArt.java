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

final class LocalArt {
    static Bitmap[] load(File base,File cache)throws Exception {
        return new Bitmap[]{
        read(base,cache,"Payload/iFuse.app/data.vfs",3395221,8595,0,0,"1757d3e2375973c09332c6c0697ac54826b4207266976c6a198eb73f0a3c7f52"),
        read(base,cache,"Payload/iFuse.app/data.vfs",180926,4349,0,0,"e6f6e2f6a117beb361116611cf0b2e25dca1a3028fd986ff8a87da80d404089b"),
        read(base,cache,"Payload/iFuse.app/data.vfs",3494948,14714,0,0,"abd46991c88b8ce179fb339f71b0174c554d47b9da09c3aea7f5c302d829ed0b"),
        read(base,cache,"Payload/iFuse.app/data.vfs",5211234,5178,0,0,"6d3ca6d363134639d034b6e2e336efe20426af64e9656c76c68913efbab352cf"),
        read(base,cache,"Payload/iFuse.app/data.vfs",26068,15275,0,0,"fcf5a7af4e660ef9eb6bb512a994c88e95688c3d0bf80e93741ce6c4d9a66cc1")
        };
    }
    static Bitmap read(File base,File cache,String name,int offset,int size,int w,int h,String hash)throws Exception{
        if(Thread.interrupted())throw new InterruptedException();
        byte[] b=new byte[size];
        try(RandomAccessFile f=new RandomAccessFile(new File(base,name),"r")){
            f.seek(offset);f.readFully(b);
        }
        byte[] digest=MessageDigest.getInstance("SHA-256").digest(b);
        for(int i=0;i<32;i++)if((digest[i]&255)!=Integer.parseInt(hash.substring(i*2,i*2+2),16))throw new IOException(name);
        if(w==0){
            Bitmap image=BitmapFactory.decodeByteArray(b,0,size);
            if(image==null)throw new IOException(name);
            return image;
        }
        File cached=new File(cache,"living1-"+hash);
        if(cached.length()==w*h*4+32){
            byte[] data=new byte[w*h*4],check=new byte[32];
            try(RandomAccessFile f=new RandomAccessFile(cached,"r")){
                f.readFully(check);f.readFully(data);
                if(MessageDigest.isEqual(check,MessageDigest.getInstance("SHA-256").digest(data))){
                    Bitmap result=Bitmap.createBitmap(w,h,Bitmap.Config.ARGB_8888);
                    result.copyPixelsFromBuffer(java.nio.ByteBuffer.wrap(data));return result;
                }
            }catch(IOException ignored){}
        }
        byte[] rgba=new byte[w*h*2];
        if(b.length==rgba.length)rgba=b;
        else{
            int pos=0;
            for(int j=12;j<b.length;){
                int n=b[j++]&255,v=b[j++]&255;
                if(n>0){java.util.Arrays.fill(rgba,pos,pos+n,(byte)v);pos+=n;}
                else{System.arraycopy(b,j,rgba,pos,v);pos+=v;j+=v;}
            }
            if(pos!=rgba.length)throw new IOException(name);
        }
        int[] pixels=new int[w*h];
        for(int j=0;j<pixels.length;j++){
            int v=(rgba[2*j]&255)|((rgba[2*j+1]&255)<<8);
            pixels[j]=((v&15)*17<<24)|((v>>12)*17<<16)|(((v>>8)&15)*17<<8)|((v>>4)&15)*17;
        }
        Bitmap result=Bitmap.createBitmap(pixels,w,h,Bitmap.Config.ARGB_8888);
        try{
            byte[] data=new byte[w*h*4];result.copyPixelsToBuffer(java.nio.ByteBuffer.wrap(data));
            File temp=File.createTempFile("living","part",cache);
            try(java.io.FileOutputStream stream=new java.io.FileOutputStream(temp)){
                stream.write(MessageDigest.getInstance("SHA-256").digest(data));stream.write(data);
            }
            if(!temp.renameTo(cached))temp.delete();
        }catch(IOException ignored){}
        return result;
    }
}
