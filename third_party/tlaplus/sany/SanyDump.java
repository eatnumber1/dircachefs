// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Dumps what the pinned TLA+ tools make of a specification, for
// formal/spec_check: the semantic tree SANY builds of the module and
// everything it extends, exported by SANY's own XMLExporter code, and what
// TLC's own configuration reader (tlc2.tool.impl.ModelConfig) makes of each
// .cfg given. See third_party/tlaplus/README.md.
//
// Usage: SanyDump SPEC.tla [CONFIG.cfg ...], the XML document on stdout.
// Exit status 0: the document is complete. 1: SANY or the configuration
// reader rejected the input; the reason, with file and line, is on stderr.
// 2: the command line is wrong.
//
// XMLExporter.main is not used: it validates its output against a schema it
// fetches from a web server (http://tla.msr-inria.inria.fr/tlaps/sany.xsd),
// which a hermetic test cannot reach. This class runs the same steps without
// the validation.

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.PrintStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import javax.xml.parsers.DocumentBuilderFactory;
import javax.xml.transform.OutputKeys;
import javax.xml.transform.Transformer;
import javax.xml.transform.TransformerFactory;
import javax.xml.transform.dom.DOMSource;
import javax.xml.transform.stream.StreamResult;
import org.w3c.dom.Document;
import org.w3c.dom.Element;
import tla2sany.drivers.SANY;
import tla2sany.modanalyzer.SpecObj;
import tla2sany.parser.SimpleCharStream;
import tla2sany.parser.TLAplusParserTokenManager;
import tla2sany.parser.Token;
import tla2sany.semantic.ModuleNode;
import tla2sany.xml.SymbolContext;
import tlc2.tool.ConfigFileException;
import tlc2.tool.impl.ModelConfig;
import tlc2.util.Vect;
import util.SimpleFilenameToStream;

public final class SanyDump {
  // The lexical state in which ModelConfig reads a configuration file: 2, the
  // literal ModelConfig.parse passes to TLAplusParserTokenManager in the
  // pinned tla2tools.jar (javap -c); TLAplusParserConstants.SPEC is 2.
  private static final int CONFIG_LEXICAL_STATE = 2;

  private SanyDump() {}

  public static void main(String[] args) throws Exception {
    if (args.length < 1) {
      System.err.println("usage: SanyDump SPEC.tla [CONFIG.cfg ...]");
      System.exit(2);
    }
    // SANY reports its progress on System.out; the document goes to the
    // stream System.out was.
    PrintStream document = System.out;
    System.setOut(System.err);
    int status = 0;
    try {
      Document doc = DocumentBuilderFactory.newInstance().newDocumentBuilder().newDocument();
      Element root = doc.createElement("sany");
      doc.appendChild(root);
      root.appendChild(exportModules(doc, args[0]));
      Element configs = doc.createElement("configs");
      root.appendChild(configs);
      for (int i = 1; i < args.length; i++) {
        configs.appendChild(exportConfig(doc, args[i]));
      }
      Transformer transformer = TransformerFactory.newInstance().newTransformer();
      transformer.setOutputProperty(OutputKeys.INDENT, "no");
      transformer.transform(new DOMSource(doc), new StreamResult(document));
    } catch (Rejected e) {
      System.err.println(e.getMessage());
      status = 1;
    }
    document.flush();
    System.exit(status);
  }

  // SANY or the configuration reader refused the input.
  private static final class Rejected extends Exception {
    private static final long serialVersionUID = 1L;

    Rejected(String message) {
      super(message);
    }
  }

  // XMLExporter.main's steps, up to its validation: the context of every
  // symbol, then each module of the specification.
  private static Element exportModules(Document doc, String path) throws Exception {
    File file = new File(path).getAbsoluteFile();
    SpecObj spec = new SpecObj(file.getPath(), new SimpleFilenameToStream(new String[] {file.getParent()}));
    int status = SANY.frontEndMain(spec, file.getPath(), System.err);
    // A syntax error leaves no root module; a semantic one sets the error level.
    if (status != 0 || spec.getErrorLevel() != 0 || spec.getExternalModuleTable() == null
        || spec.getExternalModuleTable().getRootModule() == null) {
      throw new Rejected(path + ": SANY rejected the specification (messages above)");
    }
    Element modules = doc.createElement("modules");
    SymbolContext context = new SymbolContext();
    for (ModuleNode module : spec.getExternalModuleTable().getModuleNodes()) {
      modules.appendChild(module.export(doc, context));
    }
    modules.insertBefore(context.getContextElement(doc), modules.getFirstChild());
    Element rootName = doc.createElement("RootModule");
    rootName.appendChild(doc.createTextNode(spec.getName()));
    modules.insertBefore(rootName, modules.getFirstChild());
    return modules;
  }

  private static Element exportConfig(Document doc, String path) throws Exception {
    File file = new File(path).getAbsoluteFile();
    Element config = doc.createElement("config");
    config.setAttribute("file", path);
    // The tokens, for their line numbers: ModelConfig keeps none.
    List<Token> tokens = new ArrayList<>();
    try (InputStream in = new FileInputStream(file)) {
      TLAplusParserTokenManager lexer =
          new TLAplusParserTokenManager(new SimpleCharStream(in, 1, 1), CONFIG_LEXICAL_STATE);
      for (Token t = ModelConfig.getNextToken(lexer); t.kind != 0; t = ModelConfig.getNextToken(lexer)) {
        tokens.add(t);
      }
    } catch (IOException e) {
      throw new Rejected(path + ": cannot be read: " + e);
    }
    ModelConfig model = new ModelConfig(file.getPath(), new SimpleFilenameToStream(new String[] {file.getParent()}));
    try {
      model.parse();
    } catch (ConfigFileException e) {
      throw new Rejected(path + ": TLC's configuration reader rejected it: " + e.getMessage());
    }
    for (Token t : tokens) {
      Element token = doc.createElement("token");
      token.setAttribute("line", Integer.toString(t.beginLine));
      token.setAttribute("keyword", Boolean.toString(isKeyword(t.image)));
      token.appendChild(doc.createTextNode(t.image));
      config.appendChild(token);
    }
    Vect<?> constants = model.getConstants();
    for (int i = 0; i < constants.size(); i++) {
      Vect<?> assignment = (Vect<?>) constants.elementAt(i);
      add(doc, config, "constant", assignment.elementAt(0).toString(), assignment.elementAt(1).toString());
    }
    for (Object entry : model.getOverrides().entrySet()) {
      Map.Entry<?, ?> override = (Map.Entry<?, ?>) entry;
      add(doc, config, "override", override.getKey().toString(), override.getValue().toString());
    }
    // Per-module assignments and overrides (`M!c = v`): not read by the checks.
    for (Object module : model.getModConstants().keySet()) {
      add(doc, config, "module_constant", module.toString(), "");
    }
    for (Object module : model.getModOverrides().keySet()) {
      add(doc, config, "module_override", module.toString(), "");
    }
    addAll(doc, config, "invariant", model.getInvariants());
    addAll(doc, config, "property", model.getProperties());
    addAll(doc, config, "constraint", model.getConstraints());
    addAll(doc, config, "action_constraint", model.getActionConstraints());
    addNamed(doc, config, "init", model.getInit());
    addNamed(doc, config, "next", model.getNext());
    addNamed(doc, config, "specification", model.getSpec());
    addNamed(doc, config, "view", model.getView());
    addNamed(doc, config, "symmetry", model.getSymmetry());
    addNamed(doc, config, "type", model.getType());
    addNamed(doc, config, "type_constraint", model.getTypeConstraint());
    // Not checked for a deadlock: CHECK_DEADLOCK FALSE.
    if (!model.getCheckDeadlock()) {
      add(doc, config, "check_deadlock", "FALSE", "");
    }
    return config;
  }

  private static boolean isKeyword(String image) {
    return Arrays.asList(ModelConfig.ALL_KEYWORDS).contains(image);
  }

  private static void add(Document doc, Element parent, String tag, String name, String value) {
    Element e = doc.createElement(tag);
    e.setAttribute("name", name);
    e.setAttribute("value", value);
    parent.appendChild(e);
  }

  private static void addAll(Document doc, Element parent, String tag, Vect<?> names) {
    for (int i = 0; i < names.size(); i++) {
      add(doc, parent, tag, names.elementAt(i).toString(), "");
    }
  }

  private static void addNamed(Document doc, Element parent, String tag, String name) {
    if (name != null && !name.isEmpty()) {
      add(doc, parent, tag, name, "");
    }
  }
}
