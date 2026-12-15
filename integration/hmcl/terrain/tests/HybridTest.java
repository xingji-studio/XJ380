// SPDX-License-Identifier: Apache-2.0
package xjdepth;

import static org.lwjgl.opengl.GL11C.*;
import static org.lwjgl.opengl.GL13C.*;
import static org.lwjgl.opengl.GL20C.*;
import static org.lwjgl.opengl.GL30C.*;
import static xjdepth.SelfTest.*;

import java.io.*;
import java.util.*;
import org.joml.Matrix4f;
import org.lwjgl.opengl.GL;

public final class HybridTest
{
    static Object solid, cutout, mipped, translucent;
    static java.util.List<Object> sections = new ArrayList<>();
    static double camera = 8;
    static float yaw;

    static Object section(Object pass, Object vb, int z) throws Exception
    {
        Class<?> u = Class.forName("sun.misc.Unsafe");
        var f = u.getDeclaredField("theUnsafe");
        f.setAccessible(true);
        Object unsafe = f.get(null);
        var alloc = u.getDeclaredMethod("allocateInstance", Class.class);
        Object s = alloc.invoke(unsafe, Class.forName("fwg$b")), m = alloc.invoke(unsafe, Class.forName("fwg$a"));
        SnapshotTest.set(m, "b", new HashSet<>(List.of(pass)));
        SnapshotTest.set(s, "i", Map.of(pass, vb));
        SnapshotTest.set(s, "c", new java.util.concurrent.atomic.AtomicReference<Object>(m));
        SnapshotTest.set(
                s, "l", Class.forName("hx$a").getConstructor(int.class, int.class, int.class).newInstance(0, 0, z));
        return s;
    }

    static int atlasId;
    static final int W = 854, H = 480;
    static final Matrix4f proj = new Matrix4f().perspective((float) Math.toRadians(70), (float) W / H, .05f, 768);
    static final Object[] buffers = new Object[5];
    static final float[][] pos = {{-8, -8, -8}, {8, -8, -8}, {-24, -8, -8}, {-8, -8, -80}, {-8, -8, -100}};

    static Object create(int tag, boolean hole) throws Exception
    {
        return Class.forName("RealShader", true, extra)
                .getMethod("mesh", int.class, boolean.class)
                .invoke(null, tag, hole);
    }

    static int[] render(int[] p, boolean mod) throws Exception
    {
        Matrix4f model = new Matrix4f().rotateY(yaw);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        var draw = Class.forName("RealShader", true, extra).getMethod("draw", Object.class);
        int i = 0;
        for (Object label : new Object[] {solid, cutout, mipped, translucent})
        {
            int prog = p[i];
            glUseProgram(prog);
            glUniformMatrix4fv(glGetUniformLocation(prog, "ModelViewMat"), false, model.get(new float[16]));
            glUniformMatrix4fv(glGetUniformLocation(prog, "ProjMat"), false, proj.get(new float[16]));
            glUniform1f(glGetUniformLocation(prog, "FogStart"), 200);
            glUniform1f(glGetUniformLocation(prog, "FogEnd"), 500);
            if (mod)
                Cull.begin(label, solid, cutout, mipped, translucent, solid, solid, solid, model, proj, sections,
                        camera, 8, 8, 0);
            if (i < 2 || i == 3)
            {
                float z = i == 0 ? -8f : i == 3 ? -40f : -80f;
                float x = (float) -camera;
                if (!mod || !Cull.skip(buffers[i], x, -8, z))
                {
                    glUniform3f(glGetUniformLocation(prog, "ChunkOffset"), x, -8, z);
                    draw.invoke(null, buffers[i]);
                }
            }
            if (mod) Cull.end();
            i++;
        }
        int[] out = new int[W * H];
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, out);
        check(glGetError() == 0, "gl error");
        return out;
    }

    public static void main(String[] args) throws Exception
    {
        for (String name : new String[] {"ftf", "eqe", "gem"})
            Class.forName(name, false, SelfTest.class.getClassLoader()).getDeclaredMethods();
        System.load(new File("egl.so").getAbsolutePath());
        check(context() == 0, "EGL");
        GL.createCapabilities();
        Class.forName("com.mojang.blaze3d.systems.RenderSystem").getMethod("initRenderThread").invoke(null);
        Class.forName("aa").getMethod("a").invoke(null);
        Class.forName("ahi").getMethod("a").invoke(null);
        Class<?> rt = Class.forName("ftp");
        solid = rt.getMethod("c").invoke(null);
        cutout = rt.getMethod("d").invoke(null);
        mipped = rt.getMethod("e").invoke(null);
        translucent = rt.getMethod("f").invoke(null);
        glBindFramebuffer(GL_FRAMEBUFFER, glGenFramebuffers());
        int color = glGenTextures();
        glBindTexture(GL_TEXTURE_2D, color);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0L);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        int depthTex = glGenTextures();
        glBindTexture(GL_TEXTURE_2D, depthTex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, W, H, 0, GL_DEPTH_COMPONENT, GL_FLOAT, 0L);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depthTex, 0);
        check(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "framebuffer");
        glViewport(0, 0, W, H);
        glEnable(GL_BLEND);
        org.lwjgl.opengl.GL14C.glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
        glEnable(GL_CULL_FACE);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glClearColor(.05f, .25f, .3f, 1);
        for (int i = 0; i < 2; i++)
        {
            glActiveTexture(GL_TEXTURE0 + i);
            int tex = glGenTextures();
            if (i == 0) atlasId = tex;
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, new int[] {-1});
        }
        int[] prog = new int[] {program("rendertype_solid", true), program("rendertype_cutout_mipped", true),
                program("rendertype_cutout", true), program("rendertype_translucent", true)};
        Cull.atlas(solid, solid, atlasId, 64, 64, 0);
        Cull.sprite(solid, null, 0, .05f, 0, .05f);
        buffers[0] = create(3, false);
        buffers[1] = create(1, false);
        buffers[3] = create(7, false);
        // The test uses an opaque white texture in place of the game atlas.
        Cull.map.get(buffers[0]).opaque = Cull.map.get(buffers[0]).faces;
        sections.add(section(solid, buffers[0], 0));
        sections.add(section(cutout, buffers[1], -72));
        sections.add(section(translucent, buffers[3], -32));
        var resort = Class.forName("RealShader", true, extra).getMethod("resort", Object.class);
        var update = Class.forName("RealShader", true, extra)
                             .getMethod("rebuild", Object.class, int.class, boolean.class, float.class);
        int observedTrain = 0;
        for (int step = 0; step < 82; step++)
        {
            if (step == 15) resort.invoke(null, buffers[3]);
            if (step >= 18 && step < 29)
            {
                yaw = (float) Math.sin(step * .45) * .32f;
                camera = 8 + (step - 10) * .03;
            }
            if (step == 30)
            {
                yaw = 0;
                camera = 8;
                glClearColor(.05f, .25f, .3f, 0);
                glClear(GL_COLOR_BUFFER_BIT);
                glColorMask(true, true, true, false);
            }
            if (step == 47)
            {
                glColorMask(true, true, true, true);
                glClearColor(.05f, .25f, .3f, 1);
                camera = 8.5;
                update.invoke(null, buffers[0], 3, true, 1f);
            }
            if (step == 64)
            {
                Collections.reverse(sections);
                update.invoke(null, buffers[0], 3, false, 1f);
            }
            if (step == 74) Collections.reverse(sections);
            long previous = Arrays.stream(Cull.hidden).sum();
            int[] a = render(prog, false), b = render(prog, true);
            check(Arrays.equals(a, b), "mismatch step=" + step + " index=" + Arrays.mismatch(a, b));
            if (Cull.fullFrame == Cull.frame)
            {
                observedTrain++;
                check(Arrays.stream(Cull.hidden).sum() == previous, "training frame skipped");
            }
        }
        Cull.stats();
        check(Cull.trained >= 3 && Cull.cpuWins >= 1 && Cull.gpuWins >= 1 && Cull.cpuHidden[1] > 0
                        && Cull.cpuHidden[3] > 0 && Cull.trainSkips == 0 && observedTrain == Cull.trained,
                "modes");
        check(!Cull.disabled && !Cull.cpuFault && !Cull.depthFault, "failed policy");
        System.out.println("PASS 82 hybrid frames, CPU motion + GPU stationary + CPU weak sampling + changes, "
                           + "training frames fully drawn");
    }
}
