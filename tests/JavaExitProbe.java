// SPDX-License-Identifier: Apache-2.0
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.locks.LockSupport;

public class JavaExitProbe {
    private static void child() throws Exception {
        System.err.println("CHILD_STARTED");
        Thread diagnostic = new Thread(() -> {
            try { Thread.sleep(60_000); }
            catch (InterruptedException ignored) { return; }
            System.err.println("EXIT_CHILD_STALLED");
            for (Map.Entry<Thread, StackTraceElement[]> entry : Thread.getAllStackTraces().entrySet()) {
                System.err.println(entry.getKey().getName() + " " + entry.getKey().getState());
                for (StackTraceElement frame : entry.getValue()) System.err.println("  " + frame);
            }
        }, "exit-diagnostic");
        diagnostic.setDaemon(true);
        diagnostic.start();
        CountDownLatch ready = new CountDownLatch(12);
        for (int i = 0; i < 12; ++i) {
            long delay = i % 2 == 0 ? 1_000L : 1_000_000_000L;
            Thread thread = new Thread(() -> {
                ready.countDown();
                while (true) LockSupport.parkNanos(delay);
            }, "exit-waiter-" + i);
            thread.setDaemon(true);
            thread.start();
        }
        System.err.println("THREADS_STARTED");
        ready.await();
        System.err.println("WAITERS_READY");
        Thread.sleep(30);
        System.out.println("EXIT_CHILD_READY");
        System.err.println("EXIT_REQUEST");
        System.exit(0); // Terminate daemon threads while their futex waits are active.
    }

    public static void main(String[] args) throws Exception {
        if (args.length == 1 && args[0].equals("child")) { child(); return; }
        if (!System.getProperty("java.vm.info").contains("mixed")) throw new AssertionError("JIT disabled");
        Path directory = Path.of(args[0]);
        Files.createDirectories(directory);
        for (int round = 1; round <= 4; ++round) {
            Process process = new ProcessBuilder(System.getProperty("xj380.java.executable", "/usr/bin/java17"),
                    "-Djava.security.egd=file:/dev/urandom", "-cp", System.getProperty("java.class.path"),
                    "JavaExitProbe", "child").redirectError(directory.resolve("child-" + round + ".stderr").toFile()).start();
            System.out.println("EXIT_CHILD_START round=" + round + " pid=" + process.pid());
            CompletableFuture<byte[]> output = CompletableFuture.supplyAsync(() -> {
                try { return process.getInputStream().readAllBytes(); }
                catch (Exception error) { throw new RuntimeException(error); }
            });
            try {
                if (!process.waitFor(90, TimeUnit.SECONDS)) throw new AssertionError("child exit timed out");
                if (process.exitValue() != 0) throw new AssertionError("child exit " + process.exitValue());
                String text = new String(output.get(15, TimeUnit.SECONDS), StandardCharsets.UTF_8);
                if (!text.equals("EXIT_CHILD_READY\n")) throw new AssertionError("missing output/EOF: " + text);
                System.out.println("EXIT_PASS round=" + round);
            } finally {
                if (process.isAlive()) process.destroyForcibly().waitFor(10, TimeUnit.SECONDS);
            }
        }
        System.out.println("JAVA_EXIT_PASS");
    }
}
