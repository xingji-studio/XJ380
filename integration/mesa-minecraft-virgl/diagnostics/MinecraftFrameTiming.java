// SPDX-License-Identifier: Apache-2.0
// Test-only agent. Store the same durations as the original 1.20.4 F3 chart.
package xj380.diagnostics;

import java.io.BufferedOutputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.lang.instrument.ClassFileTransformer;
import java.lang.instrument.Instrumentation;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.security.ProtectionDomain;
import java.util.HexFormat;
import jdk.internal.org.objectweb.asm.ClassReader;
import jdk.internal.org.objectweb.asm.ClassVisitor;
import jdk.internal.org.objectweb.asm.ClassWriter;
import jdk.internal.org.objectweb.asm.MethodVisitor;
import jdk.internal.org.objectweb.asm.Opcodes;

public final class MinecraftFrameTiming
{
    private static final String CHART_SHA256 = "decd0bf237b6705f636e1c314599c93da17fab5913ca6a271748f49bab1abcbb";
    private static final long[] timestamps = new long[262144];
    private static final long[] frames = new long[timestamps.length];
    private static volatile int count;
    private static volatile boolean incomplete;
    private static volatile Thread renderThread;

    public static void premain(String output, Instrumentation instrumentation)
    {
        Path path = Path.of(output);
        Runtime.getRuntime().addShutdownHook(new Thread(() -> save(path), "Frame time writer"));
        instrumentation.addTransformer(new ClassFileTransformer()
        {
            @Override
            public byte[] transform(ClassLoader loader, String name, Class<?> subject, ProtectionDomain domain,
                                    byte[] data)
            {
                if (!"exo".equals(name)) return null;
                try
                {
                    return instrument(data);
                }
                catch (Exception | LinkageError failure)
                {
                    incomplete = true;
                    System.err.println("Minecraft frame timing unavailable: " + failure);
                    return null;
                }
            }
        });
    }

    private static byte[] instrument(byte[] data) throws Exception
    {
        String digest = HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(data));
        if (!digest.equals(CHART_SHA256)) throw new IllegalArgumentException("Unexpected Minecraft 1.20.4 F3 chart");
        ClassReader reader = new ClassReader(data);
        ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        reader.accept(new ClassVisitor(Opcodes.ASM8, writer)
        {
            @Override
            public MethodVisitor visitMethod(int access, String name, String descriptor, String signature,
                                             String[] exceptions)
            {
                MethodVisitor method = super.visitMethod(access, name, descriptor, signature, exceptions);
                if (!name.equals("a") || !descriptor.equals("(J)V")) return method;
                return new MethodVisitor(Opcodes.ASM8, method)
                {
                    @Override
                    public void visitCode()
                    {
                        super.visitCode();
                        visitVarInsn(Opcodes.LLOAD, 1);
                        visitMethodInsn(Opcodes.INVOKESTATIC, "xj380/diagnostics/MinecraftFrameTiming", "record",
                                        "(J)V", false);
                    }
                };
            }
        }, 0);
        return writer.toByteArray();
    }

    public static void record(long duration)
    {
        Thread thread = Thread.currentThread();
        if (renderThread == null) renderThread = thread;
        int index = count;
        if (thread != renderThread || index == frames.length)
        {
            incomplete = true;
            return;
        }
        timestamps[index] = System.nanoTime();
        frames[index] = duration;
        count = index + 1;
    }

    private static void save(Path path)
    {
        int recorded = count;
        try (var output = new DataOutputStream(new BufferedOutputStream(
                Files.newOutputStream(path, StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE))))
        {
            output.writeBytes("XJ3MCFT1");
            output.writeLong(ProcessHandle.current().pid());
            output.writeInt(recorded);
            output.writeBoolean(incomplete || recorded == 0);
            for (int index = 0; index < recorded; ++index)
            {
                output.writeLong(timestamps[index]);
                output.writeLong(frames[index]);
            }
        }
        catch (IOException error)
        {
            System.err.println("Failed to save Minecraft frame times: " + error);
        }
    }
}
