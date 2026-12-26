// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs TLC once and writes down what it printed and how it ended: the build
// action of every tlc_test (../tlc.bzl), whose test judges the file
// (tools/tlc_test_runner.h). It is Java, which TLC needs anyway, so that no
// program of this repository is among the action's inputs: a model runs again
// when the model, TLC or the JDK changes, and not when a library of ours does.
//
//   TlcRun --output=FILE --workers=N --seconds=S [--input=FILE]... -- COMMAND...
//
// Runs COMMAND in a new directory that holds a copy of each input. In a word
// of COMMAND, {root} stands for the directory this program started in, {tmp}
// for an empty directory and {workers} for N, or the number of CPUs if that is
// smaller. FILE gets what COMMAND printed, and then the line
// "tlc_run: exit status S".
//
// Fails, and so leaves nothing in Bazel's cache, if TLC did not come to an end
// of its own within S seconds: a signal, a JVM that could not start or a system
// error says nothing about the model, and the next run may end otherwise.

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.Set;
import java.util.concurrent.TimeUnit;
import java.util.stream.Stream;
import tlc2.output.EC.ExitStatus;

public final class TlcRun {
  // How TLC ends when the model, the specification or the configuration
  // decides it. Not ERROR, with which it ends for every error it has no other
  // status for: no memory and a full disk are among them. The compiler copies
  // the numbers here.
  private static final Set<Integer> TLCS_OWN =
      Set.of(
          ExitStatus.SUCCESS,
          ExitStatus.VIOLATION_ASSUMPTION,
          ExitStatus.VIOLATION_DEADLOCK,
          ExitStatus.VIOLATION_SAFETY,
          ExitStatus.VIOLATION_LIVENESS,
          ExitStatus.VIOLATION_ASSERT,
          ExitStatus.FAILURE_SPEC_EVAL,
          ExitStatus.FAILURE_SAFETY_EVAL,
          ExitStatus.FAILURE_LIVENESS_EVAL,
          ExitStatus.ERROR_SPEC_PARSE,
          ExitStatus.ERROR_CONFIG_PARSE);

  private TlcRun() {}

  private static void removeAll(Path path) throws IOException {
    if (!Files.exists(path)) {
      return;
    }
    try (Stream<Path> tree = Files.walk(path)) {
      for (Path each : tree.sorted(Comparator.reverseOrder()).toList()) {
        Files.delete(each);
      }
    }
  }

  public static void main(String[] args) throws IOException, InterruptedException {
    Path output = null;
    int workers = 0;
    int seconds = 0;
    List<Path> inputs = new ArrayList<>();
    int next = 0;
    for (; !args[next].equals("--"); ++next) {
      String[] option = args[next].split("=", 2);
      switch (option[0]) {
        case "--output" -> output = Path.of(option[1]).toAbsolutePath();
        case "--workers" -> workers = Integer.parseInt(option[1]);
        case "--seconds" -> seconds = Integer.parseInt(option[1]);
        case "--input" -> inputs.add(Path.of(option[1]));
        default -> throw new IllegalArgumentException(args[next]);
      }
    }
    workers = Math.min(workers, Runtime.getRuntime().availableProcessors());

    // TLC writes its states beside the modules, and all modules must be in one
    // directory.
    Path scratch = Path.of(output + ".scratch");
    removeAll(scratch);
    Path work = Files.createDirectories(scratch.resolve("tlc"));
    Path tmp = Files.createDirectories(scratch.resolve("tmp"));
    for (Path input : inputs) {
      Files.copy(input, work.resolve(input.getFileName()));
    }

    List<String> command = new ArrayList<>();
    for (String word : List.of(args).subList(next + 1, args.length)) {
      command.add(
          word.replace("{root}", Path.of("").toAbsolutePath().toString())
              .replace("{tmp}", tmp.toString())
              .replace("{workers}", Integer.toString(workers)));
    }
    ProcessBuilder tlc =
        new ProcessBuilder(command)
            .directory(work.toFile())
            .redirectErrorStream(true)
            .redirectOutput(output.toFile());
    tlc.environment().put("TMPDIR", tmp.toString());
    Process run = tlc.start();
    boolean ended = run.waitFor(seconds, TimeUnit.SECONDS);
    if (!ended) {
      run.destroyForcibly();
    }
    int status = run.waitFor();
    if (!ended || !TLCS_OWN.contains(status)) {
      Files.copy(output, System.out);
      System.err.println(
          "tlc_run: TLC did not end by itself"
              + (ended ? "" : " within " + seconds + " s")
              + ": exit status "
              + status);
      System.exit(1);
    }
    Files.writeString(
        output, "\ntlc_run: exit status " + status + "\n", StandardOpenOption.APPEND);
    removeAll(scratch);
  }
}
