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

final class Stage extends BaseScene {
    static final boolean atlasMode=false;
    static final int CELLS=48, CELL=80;
    static int[] png(byte[] b)throws IOException{
        Bitmap m=BitmapFactory.decodeByteArray(b,0,b.length);
        if(m==null)throw new IOException("png");
        int w=m.getWidth(),h=m.getHeight();
        int[] px=new int[w*h+1];px[0]=w;m.getPixels(px,1,w,0,0,w,h);m.recycle();return px;
    }
    File material;
    int[] choices;
    Mini[] models;
    Bitmap[] frames;
    final RectF target=new RectF();
    final Rect cell=new Rect();
    void prepare(File base,File cache)throws Exception{
        choices=new int[4];
        int n=(Mini.spans.length-2)/4;
        int[] ids=new int[n];for(int i=0;i<n;i++)ids[i]=i;
        frames=new Bitmap[4];next=new Bitmap[4];models=new Mini[4];
        try(RandomAccessFile f=new RandomAccessFile(new File(base,second?"data.vfs":"Payload/iFuse.app/data.vfs"),"r")){
            for(int i=0;i<4;i++){
                int j=i+rnd.nextInt(n-i);choices[i]=ids[j];ids[j]=ids[i];
                Mini m=new Mini(f,choices[i],Stage::png,i>0?models[0].wheel:null);
                if(second&&material!=null&&!lite&&!atlasMode){
                    m.car.material(material);m.driver.material(material);
                }
                models[i]=m;
                Bitmap frame=Bitmap.createBitmap(Mini.N,Mini.N,Bitmap.Config.ARGB_8888);
                if(!atlasMode&&!lite){frames[i]=frame;next[i]=Bitmap.createBitmap(Mini.N,Mini.N,Bitmap.Config.ARGB_8888);}
                else frames[i]=atlas(m,cache,choices[i],frame);
            }
        }catch(Exception|OutOfMemoryError problem){
            models=null;frames=null;choices=null;
            android.util.Log.w("Living","Sprite fallback",problem);return;
        }
        if(atlasMode||lite)models=null;
    }
    Bitmap atlas(Mini m,File dir,int id,Bitmap temp)throws Exception{
        String key=Mini.spans[id*4].sha;
        File file=new File(dir,"living4-v1-"+key);
        int dimX=8*CELL,dimY=12*CELL;
        Bitmap b=Bitmap.createBitmap(dimX,dimY,Bitmap.Config.ARGB_8888);
        java.nio.ByteBuffer buf=java.nio.ByteBuffer.allocate(b.getByteCount());
        MessageDigest hash=MessageDigest.getInstance("SHA-256");
        if(file.length()==buf.capacity()+32){
            try(RandomAccessFile f=new RandomAccessFile(file,"r")){
                byte[] sig=new byte[32];f.readFully(sig);f.readFully(buf.array());
                if(MessageDigest.isEqual(sig,hash.digest(buf.array()))){b.copyPixelsFromBuffer(buf);return b;}
            }catch(IOException ignored){}
        }
        Canvas out=new Canvas(b);
        for(int i=0;i<CELLS*2;i++){
            if(Thread.currentThread().isInterrupted())throw new InterruptedException();
            m.paint(i*TAU/CELLS,i<CELLS?0:.96f,0,i<CELLS?0:.085f);
            temp.setPixels(m.pixels,0,Mini.N,0,0,Mini.N,Mini.N);
            int x=i%8*CELL,y=i/8*CELL;cell.set(x,y,x+CELL,y+CELL);
            out.drawBitmap(temp,null,cell,p);
        }
        b.copyPixelsToBuffer(buf);
        try{
            File part=File.createTempFile("race",".part",dir);
            try(java.io.FileOutputStream stream=new java.io.FileOutputStream(part)){
                stream.write(hash.digest(buf.array()));stream.write(buf.array());
            }finally{if(part.length()!=buf.capacity()+32||!part.renameTo(file))part.delete();}
        }catch(IOException ignored){}
        return b;
    }
    boolean baked;
    Bitmap[] next;
    void paintPose(Kart k,Bitmap b){
        Mini m=models[k.slot];
        m.front=k.steer*.018f-k.drift*.6f;
        m.paint(k.yaw+k.drift,k.roll*.0174533f,k.steer*.008f+k.drift*.16f,.038f*sin(k.roll*.004f+k.driver)+k.power*.092f);
        b.setPixels(m.pixels,0,Mini.N,0,0,Mini.N,Mini.N);
    }
    // Prepare the next display list after the current traversal, never on the RenderThread.
    // The two alternating bitmap sets protect the one already submitted to HWUI.
    void bake(){
        if(models==null||next==null)return;
        for(Kart k:grid){
            Bitmap b=next[k.slot];paintPose(k,b);b.prepareToDraw();
        }
        Bitmap[] spare=frames;frames=next;next=spare;baked=true;
    }
    void racer(Canvas c,Kart k){
        float yaw=k.yaw+k.drift,s=k.size*.67f;
        float dx=sin(yaw),dy=.36f*cos(yaw);
        if(k.power>.13f){
            for(int j=-1;j<=1;j+=2){
                float x=k.x-s*(.73f*dx+.21f*j*cos(yaw)),y=k.y+s*(.22f-.73f*dy+.075f*j*dx);
                float l=s*k.power*(.59f+.17f*sin(time*54+j));
                line(c,x,y,x-l*dx,y-l*dy,s*.104f,second?0xe429cfff:0xe4ff7117);
                line(c,x,y,x-l*dx*.69f,y-l*dy*.69f,s*.047f,0xfffff4ae);
            }
        }
        Bitmap b=frames[k.slot];
        c.save();c.translate(k.x,k.y);
        target.set(-s,-s,s,s);
        p.setColor(-1);
        if(models!=null){
            if(!baked||Math.abs(sin(k.yaw+k.drift-models[k.slot].pose))>.064f)paintPose(k,b);
            c.drawBitmap(b,null,target,p);
        }else{
            float f=((yaw+TAU)%TAU)*CELLS/TAU;
            c.rotate(k.steer*.38f);
            int i=(int)f;
            for(int j=0;j<2;j++){
                int q=(i+j)%CELLS+(((int)(k.roll/45)&1)*CELLS);
                int x=q%8*CELL,y=q/8*CELL;cell.set(x,y,x+CELL,y+CELL);
                if(j==1)p.setAlpha((int)(255*(f-i)));
                c.drawBitmap(b,cell,target,p);
            }
            p.setAlpha(255);
        }
        c.restore();
    }


    static final boolean second=false;
    static final float TAU=(float)(Math.PI*2);
    static final class Kart { float lastX,lastY,saveX,saveY;
        int driver,car,color,slot,rank;
        float yaw,drift,spring,power,phase,advance,rate,rate2;
        float t,speed,base,x,y,angle,lane,offset,boost,cool,roll,size,direction,steer;
    }
    static final int STYLE=second?2:1;
    float course,nextDuel,age,duration;
    int passes,waiting=-1,previous=-1;
    Kart chase,defend;
    final Kart[] grid=new Kart[4],order=new Kart[4];
    final android.graphics.Path rim=new android.graphics.Path(),road=new android.graphics.Path();
    final android.graphics.Path kerb=new android.graphics.Path(),inlay=new android.graphics.Path();
    final android.graphics.Path clip=new android.graphics.Path();
    final android.graphics.Path body=new android.graphics.Path();
    final int[] colors={0xffed5233,0xffe98ad3,0xff56c47e,0xff85b6e7,0xfff7b426,0xff5398ed,0xffc5d849,0xffae83ea};

    void remember(){for(Kart a:grid){a.lastX=a.x;a.lastY=a.y;}}
    void mix(float f){
        for(Kart a:grid){
            a.saveX=a.x;a.saveY=a.y;
            
            a.x=a.lastX+f*(a.x-a.lastX);
            a.y=a.lastY+f*(a.y-a.lastY);
        }
    }
    void restore(){for(Kart a:grid){a.x=a.saveX;a.y=a.saveY;}}
    void reset(){
        time=0;baked=false;
        int[] ids={0,1,2,3,4,5,6,7};
        course=range(0,TAU);nextDuel=range(1.8f,4.6f);
        chase=defend=null;passes=0;waiting=previous=-1;
        for(int j=0;j<4;j++){
            Kart k=order[j]=grid[j]=new Kart();
            int q=j+rnd.nextInt(8-j);k.driver=ids[q];ids[q]=ids[j];k.car=second?8+(k.driver+j)%6:1+j;
            k.slot=j;if(choices!=null)k.driver=choices[j];k.color=colors[k.driver%8];
            k.rank=j;k.phase=range(0,TAU);
            k.base=range(.87f,1.15f);k.rate=range(.42f,.81f);k.rate2=range(.26f,.39f);
            k.speed=.82f;k.t=(course+j*TAU*.25f+variation(k)+TAU)%TAU;
            position(k,0,0);
        }
        buildRoad();
        clip.reset();clip.addCircle(-.10f,-.16f,.222f,android.graphics.Path.Direction.CW);
        body.reset();body.moveTo(-.44f,.045f);body.lineTo(.04f,.075f);body.lineTo(.17f,-.026f);
        body.lineTo(.42f,.078f);body.lineTo(.46f,.22f);body.lineTo(-.41f,.24f);body.close();
    }
    float px(float a){
        float s=sin(a), c=cos(a);
        return w*(.5f+(second?-.39f:.39f)*s*(1.16f-.16f*s*s+.044f*c)+.017f*c*c);
    }
    float py(float a){
        float c=cos(a);
        return h*(.477f+.354f*c+(second?.052f*sin(2*a+.34f)-.021f*sin(3*a):.043f*sin(a)+.016f*cos(2*a)));
    }
    float smooth(float t){
        t=limit(t,0,1);return t*t*(3-2*t);
    }
    float variation(Kart k){
        return .235f*sin(k.phase+time*k.rate)+.083f*cos(k.phase*2+time*k.rate2)+.044f*sin(course*2+k.phase);
    }
    // Both borders, markings and contact patches are samples of this ribbon.
    static final int COUNT=384;
    static final float FOOT=.303f;
    float scaleAt(float a){
        return Math.min(w*.171f,h*.178f)*(.692f+.374f*py(a)/h);
    }
    float passing(float a){return 1-smooth((Math.abs(sin(a))-.32f)/.46f);}
    float half(float a){return scaleAt(a)*(.485f+.089f*passing(a));}
    float roadY(float a){return h*(.511f+.923f*(py(a)/h-.477f));}
    float tangent(float a){
        return (float)Math.atan2(roadY(a+.002f)-roadY(a-.002f),px(a+.002f)-px(a-.002f));
    }
    void position(Kart k,float widen,float side){
        float a=k.t,dir=tangent(a),dx=cos(dir),dy=sin(dir);
        float bend=limit((float)Math.atan2(sin(tangent(a+.07f)-tangent(a-.07f)),cos(tangent(a+.07f)-tangent(a-.07f)))*4,-1,1);
        k.size=scaleAt(a);
        k.yaw=(float)Math.atan2(dx*.321f,dy);
        k.direction=limit(dx*2,-1,1);
        k.angle=(float)Math.toDegrees(Math.atan2(dy,Math.abs(dx)+.11f))*.28f;
        k.steer=-bend*(5.2f+1.5f*sin(k.phase+2*a))*limit(k.speed,.5f,1.4f);
        k.drift=-bend*(.04f+.034f*cos(time*1.34f+k.phase)+k.power*.072f)*(1-widen);
        k.spring=.006f*sin(k.roll*.021f+k.driver)+.006f*sin(6*a+k.phase);
        float room=passing(a);
        float lane=(1-widen)*(.038f+.054f*room)*sin(k.phase+a*2+time*.47f)
                 +side*widen*(.024f+.294f*room);
        k.offset=lane*k.size;
        k.x=px(a)-dy*k.offset;
        k.y=roadY(a)+dx*k.offset-FOOT*k.size;
    }
    Kart at(int rank){for(Kart k:grid)if(k.rank==(rank&3))return k;throw new AssertionError();}
    static final float RUN=1.86f;
    boolean doublePass;
    void challenge(int rank){
        chase=at(rank);defend=at(rank+1);previous=rank;
        doublePass=rnd.nextInt(5)==0;
        age=0;duration=RUN*2;waiting=-1;
    }
    void tick(float d,float tilt){
        float pace=(second?.827f:.783f)+.059f*sin(time*.552f)+.031f*cos(time*1.24f);
        course=(course+pace*d)%TAU;
        if(chase==null&&time>=nextDuel){
            int rank=waiting>=0?grid[waiting].rank:((previous+1)&3);
            // Schedule a rank exchange only when its midpoint lands on a straight.
            for(int z=0;z<(waiting>=0?1:4);z++){
                int q=(rank+z)&3;
                float left=(TAU*2-course-(q+.5f)*TAU*.25f)%(TAU*.5f);
                if(left<=RUN&&left>=RUN-.014f){
                    challenge(waiting<0&&rnd.nextBoolean()?(q+2)&3:q);break;
                }
            }
        }
        float t=0,separate=0;
        if(chase!=null){
            age+=d*pace;
            t=limit(age/duration,0,1);
            separate=smooth((.5f-Math.abs(t-.5f))/.32f);
        }
        for(Kart k:grid){
            int side=0;
            if(chase!=null){
                if(k==chase||k==defend||doublePass)side=((k.rank-chase.rank)&1)==0?1:-1;
            }
            float oldX=k.x,oldY=k.y+FOOT*k.size;
            k.power+=((time<k.boost?1:0)-k.power)*d*(time<k.boost?6.8f:3.2f);
            float ahead=(at(k.rank+1).t-k.t+2*TAU)%TAU;
            float gas=k.power*smooth((ahead-.65f)/.67f);
            k.advance+=d*(gas*.55f-k.advance*1.52f);
            float delta=(variation(k)+k.advance)*(1-(side==0?0:separate));
            float a=course+(k.rank+side*smooth(t))*TAU*.25f+delta;
            float speed=((a-k.t+TAU*2.5f)%TAU-TAU*.5f)/d;
            k.speed+=(speed-k.speed)*d*12;
            k.t=(a+TAU)%TAU;
            position(k,side==0?0:separate,side);
            float dx=k.x-oldX,dy=k.y+FOOT*k.size-oldY;
            k.roll=(k.roll+(float)Math.sqrt(dx*dx+dy*dy)*57.296f/(k.size*.115f))%360;
        }
        if(t>=1){
            int r=chase.rank;
            if(doublePass){Kart c=at(r+2),b=at(r+3);int v=c.rank;c.rank=b.rank;b.rank=v;passes++;}
            chase.rank=defend.rank;defend.rank=r;
            passes++;chase=defend=null;
            nextDuel=time+(waiting>=0?.38f:range(1.25f,3.63f));
        }

        for(int i=1;i<4;i++){
            Kart k=order[i];int j=i;
            while(j>0&&order[j-1].y>k.y){order[j]=order[j-1];j--;}
            order[j]=k;
        }
    }
    void wheel(Canvas c,float x,float y,float r,float roll){
        oval(c,x,y,r,r,0xff17131b);oval(c,x,y,r*.60f,r*.60f,0xff938e99);
        c.save();c.translate(x,y);c.rotate(roll);
        line(c,-r*.47f,0,r*.47f,0,r*.22f,0xff413945);
        oval(c,0,0,r*.22f,r*.22f,0xffe1d7c7);c.restore();
    }
    void point(android.graphics.Path path,int j,float side,boolean first){
        float a=TAU*(j%COUNT)/COUNT,t=tangent(a),r=half(a)*side;
        float x=px(a)-r*sin(t),y=roadY(a)+r*cos(t);
        if(first)path.moveTo(x,y);else path.lineTo(x,y);
    }
    void ribbon(android.graphics.Path path,int start,int end,float left,float right){
        for(int j=start;j<=end;j++)point(path,j,left,j==start);
        for(int j=end;j>=start;j--)point(path,j,right,false);
        path.close();
    }
    void buildRoad(){
        road.rewind();kerb.rewind();inlay.rewind();rim.rewind();
        ribbon(road,0,COUNT,-1,1);ribbon(rim,0,COUNT,-1.065f,1.065f);
        for(int j=0;j<COUNT;j+=12){
            ribbon(kerb,j,j+5,-1.057f,-.983f);ribbon(kerb,j,j+5,.983f,1.057f);
        }
        for(int j=0;j<COUNT;j+=32)ribbon(inlay,j,j+6,-.018f,.018f);
    }
    void track(Canvas c){
        p.setStyle(Paint.Style.FILL);
        p.setColor(second?0x674a8fac:0x72c08d5b);c.drawPath(rim,p);
        p.setColor(second?0xde192536:0xdb3c2826);c.drawPath(road,p);
        p.setColor(second?0x9ed7edf4:0x6df6ddb9);c.drawPath(kerb,p);
        p.setColor(second?0x80affbff:0x68ffdfaf);c.drawPath(inlay,p);
    }

    void draw(Canvas c){
        track(c);
        for(Kart k:order){
            float r=k.size;
            float width=r*(.335f+.135f*Math.abs(sin(k.yaw)));
            oval(c,k.x,k.y+r*FOOT,width*1.1f,r*.114f,0x45070009);
            oval(c,k.x,k.y+r*FOOT,width,r*.078f,0x90080010);
            if(frames!=null){racer(c,k);continue;}
            c.save();c.translate(k.x,k.y);c.scale(k.direction<0?-r:r,r);
            c.rotate(k.angle+k.steer);c.scale(.59f+.41f*Math.abs(k.direction),1);
            if(k.power>.13f){
                float tail=.44f+.16f*sin(time*52);
                line(c,-.39f,.13f,-.42f-tail,.16f,.112f,second?0xff149fed:0xfffa6021);
                line(c,-.39f,.13f,-.38f-tail,.16f,.042f,0xffffed8c);
                line(c,-.43f,.22f,-.73f,.24f,.035f,0xffffa34a);
            }
            c.translate(0,.016f*sin(time*23+k.driver));
            if(Math.abs(k.direction)<.44f){
                // Head-on at the apex. Keep an axle on each side as the tangent changes sign.
                if(second)sprite(c,k.driver,0,-.165f,.65f,.65f);
                else part(c,0,48*(k.driver%4)+2,48*(k.driver/4)+2,44,44,0,-.16f,.011f);
                wheel(c,-.34f,.18f,.134f,k.roll);wheel(c,.34f,.18f,.134f,k.roll);
                oval(c,0,.11f,.38f,.151f,k.color);
                line(c,-.25f,.15f,.25f,.15f,.048f,0xffffe09f);
            }else if(second){
                sprite(c,k.driver,-.084f,-.17f,.62f,.62f);
                sprite(c,k.car,0,.103f,1,.5f);
                wheel(c,-.34f,.15f,.10f,k.roll);wheel(c,.067f,.235f,.116f,k.roll);
            }else{
                oval(c,-.1f,-.16f,.244f,.244f,0xff21171d);
                c.save();c.clipPath(clip);
                part(c,0,48*(k.driver%4)+2,48*(k.driver/4)+2,44,44,-.1f,-.16f,.011f);
                c.restore();
                p.setColor(k.color);c.drawPath(body,p);
                c.save();c.clipPath(body);
                part(c,k.car,0,0,64,32,0,.14f,.015f);c.restore();
                line(c,-.43f,.04f,.04f,.073f,.055f,k.color);
                line(c,.1f,.03f,.40f,.092f,.038f,0xffffc865);
                line(c,-.40f,.14f,-.43f,-.044f,.052f,0xff21171d);
                line(c,-.49f,-.045f,-.31f,-.045f,.058f,k.color);
                wheel(c,-.26f,.20f,.14f,k.roll);wheel(c,.28f,.205f,.122f,k.roll);
            }
            c.restore();
        }
    }
    boolean down(int id,float x,float y,long ms){
        Kart best=null;float score=Float.MAX_VALUE;
        for(int i=3;i>=0;i--){
            Kart k=order[i];
            float dx=(x-k.x)/(k.size*(.52f+.16f*Math.abs(sin(k.yaw))));
            float dy=(y-k.y)/(k.size*.57f);
            float dist=dx*dx+dy*dy;
            if(dist<1.12f&&dist<score){best=k;score=dist;}
        }
        if(best==null)return false;
        if(time>=best.cool){
            best.boost=time+1.48f;best.cool=time+1.88f;
            if(best!=chase){waiting=best.slot;nextDuel=Math.min(nextDuel,time+.38f);}
        }
        return true;
    }
// Software 3D compositor. All indexed buffers belong to the imported volume.
static final class Mini {
    static final boolean two=false;
    static final int N=120;
    interface PNG { int[] decode(byte[] bytes)throws Exception; }
    static final class Span {
        final int off,len;final String sha;
        Span(int o,int l,String h){off=o;len=l;sha=h;}
        byte[] read(RandomAccessFile file)throws Exception{
            if(Thread.currentThread().isInterrupted())throw new InterruptedException();
            byte[] bytes=new byte[len];file.seek(off);file.readFully(bytes);
            byte[] digest=MessageDigest.getInstance("SHA-256").digest(bytes);
            for(int i=0;i<32;i++)if((digest[i]&255)!=Integer.parseInt(sha.substring(i*2,2+i*2),16))throw new IOException("volume");
            if(bytes[0]==120||u32(bytes,0)==0x505a4c50){
                int skip=bytes[0]==120?0:12;
                java.util.zip.Inflater dec=new java.util.zip.Inflater();
                try{
                    dec.setInput(bytes,skip,len-skip);
                    byte[] buf=new byte[196608];int n=dec.inflate(buf);
                    if(!dec.finished())throw new IOException("size");
                    return java.util.Arrays.copyOf(buf,n);
                }finally{dec.end();}
            }
            return bytes;
        }
    }
    static final Span[] spans={new Span(2609292,13194,"9da1f18ffc888b1e4dd4bb33195ef68fd09dc281ce1fe1309b19b94ab144bd99"),
            new Span(5248758,10024,"b28a4d6beff3a793bc7b17b95aa7fae54c85b3a4a63f76e0b99d6094c58be91c"),
            new Span(3486014,3793,"990a86d14d996eea9f59fed5f80047d81a7a77188180fe84393923993b1786ca"),
            new Span(5692530,6269,"36e4b4576b18e33b69b77a5d953685812eeb0e9754ba4545cf19d16cd024c0f0"),
            new Span(4235117,14733,"0440b8797ab3be26e7318141b18957d225be60ac42ea1d5112794a213b61bc52"),
            new Span(4211517,7247,"6792e6368eb43b706d79f354eee6f0fd0e50df6fae83ff697184eacd27c78b59"),
            new Span(497841,5010,"e17adb1be2b18f335976d4f6d6b6a1995713a904acb1cf69b37e59bb3139fe54"),
            new Span(1403139,3875,"ca357a891321012e0b5562e6c3cc6996abf605b1048f441fa43b2e2cec6479ae"),
            new Span(201021,10161,"f901fb16ce517e596a4acc4d88737505805c0ff8426ead48bb0634821ec5629f"),
            new Span(3472476,13538,"5442d34363c900de3b858fe031aad71d82a774fa22855e8d68ce45f0c3891ab7"),
            new Span(185275,4040,"ca7eda30f5a7e7974567f56184f169239caea29ab4fc7b2d390c05a563cb9d06"),
            new Span(3494948,14714,"abd46991c88b8ce179fb339f71b0174c554d47b9da09c3aea7f5c302d829ed0b"),
            new Span(16351,9717,"3120ddd3867f47832d4c92665c97e0567ec127298d8c526c1989650857b0bd97"),
            new Span(2593594,15698,"6ab2dbbb95d6c727b1a72ed1aaa50a66fee267105630d338f9d43e75e5765549"),
            new Span(5688431,4099,"f9e0b16fc5989234fb42ad90635e6117357fd9e379eba3d8cbceb838d32e4103"),
            new Span(26068,15275,"fcf5a7af4e660ef9eb6bb512a994c88e95688c3d0bf80e93741ce6c4d9a66cc1"),
            new Span(3525157,14120,"bbdd1bf446dca1c7d186392f804da2d6036c47e3012461002115330867814c5a"),
            new Span(4201177,10340,"7cb30b2101c89f2c03217ac2c0cc6ed742075ddefab344581cd06bf964aa483f"),
            new Span(6807804,3980,"5cfe7e77984639f659dbef3985284a1b1f61f92c37d3f567598ac81bcaf03ff9"),
            new Span(180926,4349,"e6f6e2f6a117beb361116611cf0b2e25dca1a3028fd986ff8a87da80d404089b"),
            new Span(2702530,12795,"d89558379de0b84f5202285966644ae0d8c839f246dd1be07259509186f5a867"),
            new Span(2693827,8242,"362c8aa5e286e4e6c57b06a078fce4c9634bc43fea0ee20d8e2f62f04b8aca6a"),
            new Span(249870,4413,"4821987aa22835d84d0dfc333444b60249e7b15f740fb33b9cadf025475256a0"),
            new Span(4913749,4876,"cafaa6e6c13d3d2a6a506c41df9e374e414f2f56fb31c3a05ecf2bbf4c7e76b6"),
            new Span(4429108,12730,"2fadd2fab05f6abadf0ceac6bf8ef58dfe98fc216814863cc1c82d9fadf3cd44"),
            new Span(3583479,10084,"af5b541455c9e6292199fcea725f39b881945e0f80cbf32bb66f8d9047048978"),
            new Span(168877,4368,"c6bcf37167e4074f5c326631c69e82417584a7cd0c0d399f8eef43f2a02f90c0"),
            new Span(2531111,3968,"8312e84201364dbdca5da0869dbadcbb96bae11bc72dae68e2847cc15a6c0552"),
            new Span(5136528,13524,"602f6605f54384f7c5309c4c8f52343d245142aaaba688a55d43d7ec996e4d1b"),
            new Span(2653921,4656,"6a8ee43d2f79182a35a6a800678969b80a3aa11f719523b241f60144a1407e30"),
            new Span(2745200,4462,"11936ea321878d484bc61cc11841d8721a108ddf64b876283b7a024dab16416c"),
            new Span(5211234,5178,"6d3ca6d363134639d034b6e2e336efe20426af64e9656c76c68913efbab352cf"),
            new Span(2887149,562,"7bcdef414280da7743abccf0b1bc4ed427419e12c884c89b9f9958a4af1fc3a2"),
            new Span(1955261,588,"0d3d135f6797f7af4d610753d31b797d6c6a3bab83cceae5c8bb24ce124c4a3f")};
    static int u32(byte[] b,int o){return (b[o]&255)|((b[o+1]&255)<<8)|((b[o+2]&255)<<16)|(b[o+3]<<24);}
    // PVRTC1 4bpp, square POT, Morton order. Decode one mip only.
    static int interleave(int a){
        a=(a|(a<<4))&0x0f0f;a=(a|(a<<2))&0x3333;return (a|(a<<1))&0x5555;
    }
    static int[] pv(byte[] b)throws IOException{
        int w=u32(b,8);
        if(w!=u32(b,4)||w<64||w>512||(w&(w-1))!=0||b[16]!=25)throw new IOException("PVR");
        int m=w/4;
        int[] ep=new int[m*m*8],mods=new int[m*m],mode=new int[m*m];
        for(int y=0;y<m;y++)for(int x=0;x<m;x++){
            int a=52+8*(interleave(y)+2*interleave(x)),k=y*m+x;
            mods[k]=u32(b,a);int v=u32(b,a+4);mode[k]=v&1;
            for(int j=0;j<2;j++,v>>>=16){
                int t=k*8+j*4;
                if((v&32768)!=0){
                    ep[t]=(v>>10)&31;ep[t+1]=(v>>5)&31;
                    ep[t+2]=j==0?(v&30)|((v>>4)&1):v&31;ep[t+3]=15;
                }else{
                    int r=(v>>8)&15,g=(v>>4)&15;
                    ep[t]=r*2+(r>>3);ep[t+1]=g*2+(g>>3);
                    ep[t+2]=j==0?(v&14)*2+((v&14)>>2):(v&15)*2+((v>>3)&1);
                    ep[t+3]=(v>>11)&14;
                }
            }
        }
        int[] px=new int[1+w*w],shades=new int[8],weights={0,3,5,8,0,4,4,8};
        px[0]=w;
        for(int y=0;y<w;y++)for(int x=0;x<w;x++){
            int i=(x-2)>>2,j=(y-2)>>2,u=(x+2)&3,v=(y+2)&3;
            int a=((j&(m-1))*m+(i&(m-1)))*8,c=(((j+1)&(m-1))*m+(i&(m-1)))*8;
            int b1=(i&(m-1))==m-1?8-8*m:8;
            for(int q=0;q<8;q++){
                int e=((4-u)*ep[a+q]+u*ep[a+b1+q])*(4-v)+((4-u)*ep[c+q]+u*ep[c+b1+q])*v;
                shades[q]=(q&3)==3?e+(e>>4):(e>>1)+(e>>6);
            }
            int k=(y>>2)*m+(x>>2),idx=((mods[k]>>>(2*((y&3)*4+(x&3))))&3)+mode[k]*4,f=weights[idx];
            int argb=0;
            for(int q=3;q<7;q++){
                int s=q&3;
                argb=(argb<<8)|((shades[s]*(8-f)+shades[s+4]*f)>>3);
            }
            px[1+x+y*w]=idx==6?0:argb;
        }
        return px;
    }
    static final class Mesh {
        float[] x,y,z,u,v;
        int[] tri,texture;
        int count,tw,th;
        long sourceKey;
        boolean enhanced;
        // Reuse an installed RGBA mip. No archive extraction or full-size decode.
        boolean material(File file){
            if(!two||file==null||!file.isFile())return false;
            try(RandomAccessFile f=new RandomAccessFile(file,"r")){
                byte[] b=new byte[48];f.readFully(b);
                if(u32(b,0)!=0x48324b4e||u32(b,4)!=0x00315444||u32(b,44)!=44)return false;
                int countEntries=u32(b,40);
                if(countEntries<=0||countEntries>512)return false;
                for(int i=0;i<countEntries;i++){
                    f.readFully(b,0,44);
                    long key=(u32(b,0)&0xffffffffL)|((long)u32(b,4)<<32);
                    if(key!=sourceKey)continue;
                    int factor=u32(b,32),levels=u32(b,24);
                    if(u32(b,12)!=tw||u32(b,16)!=th||tw!=th||factor<1||factor>16||(factor&(factor-1))!=0)return false;
                    int size=tw*factor;
                    long offset=u32(b,36)&0xffffffffL;
                    if(offset<48+44L*countEntries)return false;
                    while(size>128){offset+=(long)size*size*4;size/=2;levels--;}
                    if(levels<1||size!=128||offset+65536>f.length())return false;
                    byte[] raw=new byte[65536];
                    f.seek(offset);f.readFully(raw);
                    int[] pixels=new int[16385];pixels[0]=128;
                    int solid=0;
                    for(int k=0;k<16384;k++){
                        int v=u32(raw,k*4);
                        pixels[k+1]=(v&0xff00ff00)|((v&255)<<16)|((v>>>16)&255);
                        if((v>>>24)>90)solid++;
                    }
                    if(solid<128)return false;
                    for(int j=0;j<count;j++){u[j]*=128f/tw;v[j]*=128f/th;}
                    tw=th=128;texture=pixels;enhanced=true;return true;
                }
            }catch(IOException ignored){}
            return false;
        }
        float minY=100,maxY=-100,minZ=100,maxZ=-100,maxX;
        Mesh(RandomAccessFile f,int idx,PNG png)throws Exception{
            byte[] data=spans[idx].read(f),image=spans[idx+1].read(f);
            texture=two?pv(image):png.decode(image);
            tw=texture[0];th=(texture.length-1)/tw;
            if(two){
                sourceKey=0xcbf29ce484222325L;
                for(int a=52;a<52+tw*th/2;a++)sourceKey=(sourceKey^(image[a]&255))*1099511628211L;
            }
            int m=0,uv=0,poly=0;
            for(int o=12;o<data.length;o+=8+u32(data,o+4)){
                int t=u32(data,o);
                if(t==0x4853454d){m=o+8;count=u32(data,o+4)/12;}
                if(t==0x56555854)uv=o+8;
                if(t==0x594c4f50&&poly==0)poly=o+8;
            }
            if(m*uv==0||poly==0||count>1200)throw new IOException("mesh");
            x=new float[count];y=new float[count];z=new float[count];u=new float[count];v=new float[count];
            for(int j=0;j<count;j++,m+=12,uv+=8){
                x[j]=u32(data,m)/65536f;y[j]=u32(data,m+4)/65536f;z[j]=u32(data,m+8)/65536f;
                maxX=Math.max(Math.abs(x[j]),maxX);
                minY=Math.min(minY,y[j]);maxY=Math.max(maxY,y[j]);
                minZ=Math.min(minZ,z[j]);maxZ=Math.max(maxZ,z[j]);
                u[j]=u32(data,uv)*tw/65536f;v[j]=(two?1:-1)*u32(data,uv+4)*th/65536f;
            }
            tri=new int[u32(data,poly+4)];boolean small=u32(data,poly+12)==5121;
            int o=poly+16;
            for(int j=0;j<tri.length;j++){
                int id=data[o++]&255;if(!small)id|=(data[o++]&255)<<8;
                if(id>=count)throw new IOException("index");tri[j]=id;
            }
        }
    }
    final int[] pixels=new int[N*N];
    final float[] depth=new float[N*N],sx=new float[1200],sy=new float[1200],sz=new float[1200];
    final Mesh car,driver,wheel;
    Mini(RandomAccessFile f,int i,PNG png,Mesh tire)throws Exception{
        driver=new Mesh(f,i*4,png);car=new Mesh(f,i*4+2,png);
        wheel=tire!=null?tire:new Mesh(f,spans.length-2,png);
    }
    float co,si,bank,front,pose;
    void paint(float yaw,float roll,float lean,float bounce){
        pose=yaw;co=(float)Math.cos(yaw);si=(float)Math.sin(yaw);bank=lean;
        java.util.Arrays.fill(pixels,0);java.util.Arrays.fill(depth,-10);
        float scale=4.65f/(car.maxZ-car.minZ);
        draw(car,scale,0,-.88f-car.minY*scale,-(car.maxZ+car.minZ)*.5f*scale,0,0);
        float size=(two?2.6f:2.36f)/(driver.maxY-driver.minY);
        draw(driver,size,0,-.53f-driver.minY*size+bounce,.24f,0,1);
        for(int i=0;i<4;i++){
            float r=i<2?.54f:.46f;
            draw(wheel,r*2/(wheel.maxY-wheel.minY),(i%2==0?-1:1)*Math.min(1.35f,Math.max(1.00f,car.maxX*scale)), -.68f+(r-.54f),i<2?1.43f:-1.42f,roll,2);
        }
    }
    void draw(Mesh mesh,float scale,float tx,float ty,float tz,float roll,int type){
        float steer=type==2&&tz<0?front:0,cs=(float)Math.cos(steer),sn=(float)Math.sin(steer);
        float cr=(float)Math.cos(roll),sr=(float)Math.sin(roll);
        for(int j=0;j<mesh.count;j++){
            float x=mesh.x[j]*scale,y=mesh.y[j]*scale,z=mesh.z[j]*scale;
            if(type==2){
                if(tx<0)x=-x;
                float tmp=cr*y-sr*z;z=sr*y+cr*z;y=tmp;
                tmp=x*cs-z*sn;z=x*sn+z*cs;x=tmp;
            }else if(type==1&&!two&&Math.abs(x)>.65f){
                float reach=Math.abs(x)-.65f;
                x=Math.copySign(.65f+reach*.18f,x);z+=reach*.65f;
            }
            x+=tx;y+=ty;z+=tz;
            if(type!=2){y+=x*bank;x-=y*bank;}
            float a=-x*co-z*si,b=-z*co+x*si;
            float d=.947f*b+.321f*y;
            float q=N*.166f/(1-.032f*d);
            sx[j]=N*.5f+q*a;sy[j]=N*.536f-q*(y*.947f-b*.321f);sz[j]=d;
        }
        int[] ids=mesh.tri;
        for(int j=0;j<ids.length;j+=3)triangle(mesh,ids[j],ids[j+1],ids[j+2]);
    }
    void triangle(Mesh mesh,int a,int b,int c){
        float ax=sx[a],ay=sy[a],az=sz[a],bx=sx[b]-ax,by=sy[b]-ay,cx=sx[c]-ax,cy=sy[c]-ay;
        float det=bx*cy-by*cx;
        if(Math.abs(det)<.08f)return;
        int l=Math.max(0,(int)Math.min(ax,Math.min(sx[b],sx[c]))),r=Math.min(N-1,(int)Math.max(ax,Math.max(sx[b],sx[c])));
        int top=Math.max(0,(int)Math.min(ay,Math.min(sy[b],sy[c]))),bot=Math.min(N-1,(int)Math.max(ay,Math.max(sy[b],sy[c])));
        float ix=cy/det,iy=-cx/det,jx=-by/det,jy=bx/det;
        float bz=sz[b]-az,cz=sz[c]-az;
        float u=mesh.u[a],v=mesh.v[a],du=mesh.u[b]-u,dv=mesh.v[b]-v,eu=mesh.u[c]-u,ev=mesh.v[c]-v;
        for(int y=top;y<=bot;y++){
            float i=(l+.5f-ax)*ix+(y+.5f-ay)*iy,j=(l+.5f-ax)*jx+(y+.5f-ay)*jy;
            for(int x=l,t=l+y*N;x<=r;x++,t++,i+=ix,j+=jx){
                if(i<-.00001f||j<-.00001f||i+j>1.00001f)continue;
                float d=az+bz*i+cz*j;if(d<=depth[t])continue;
                int tx=((int)(u+du*i+eu*j))&(mesh.tw-1),ty=((int)(v+dv*i+ev*j))&(mesh.th-1);
                int color=mesh.texture[1+ty*mesh.tw+tx];
                if((color>>>24)>90){depth[t]=d;pixels[t]=color|0xff000000;}
            }
        }
    }
}


}