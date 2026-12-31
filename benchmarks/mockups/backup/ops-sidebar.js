
(function () {
  var root = document.getElementById("nc-ops-v2");
  var folders = ["notes", "images", "audio", "status", "bridge", "models"];
  var catalog = {
    notes: [
      { id: "note-1", title: "note-1.md", path: "SD:/wai/notes/note-1.md", kind: "Note", body: "Buy milk and eggs. Saved from Tools. The file stays on SD until this record is opened." },
      { id: "groceries", title: "groceries.md", path: "SD:/wai/notes/groceries.md", kind: "Note", body: "Rice, tea, batteries for the Wiimote. Browse with D-pad, open with A. No keyboard required." },
      { id: "parcel", title: "parcel.md", path: "SD:/wai/notes/parcel.md", kind: "Note", body: "Ask about the picture after Vision reads it. Follow-up stays in chat, the note stays on the card." }
    ],
    images: [
      { id: "scan", title: "scan.png", path: "SD:/wai/images/scan.png", kind: "Image", body: "Preview loads from SD into the open-item buffer. Full pixels stay on the card until A opens this file.", preview: "PNG preview 288 x 216" },
      { id: "label", title: "label.bmp", path: "SD:/wai/images/label.bmp", kind: "Image", body: "BMP already works on the Vision screen. JPEG would land in this same folder.", preview: "BMP preview 288 x 216" }
    ],
    audio: [
      { id: "clip", title: "clip.wav", path: "SD:/wai/audio/clip.wav", kind: "Audio", body: "Voice fallback when no USB mic is attached. Hold B in chat after the bridge is up, or pick this WAV from Tools." }
    ],
    status: [
      { id: "memory", title: "Memory", path: "console status", kind: "Status", body: "MEM1 free 6.1 MB with Needle v1 resident. MEM2 free 0.39 MB with the 32M chat model loaded. These figures match the earlier Ops Console sample, not a live read." },
      { id: "storage", title: "Storage", path: "SD:/wai", kind: "Status", body: "Catalog is a directory scan. USB is the fallback root when SD is absent. The library stays on the card." },
      { id: "resident", title: "Resident models", path: "MEM1 / MEM2", kind: "Status", body: "One chat or story model stays in MEM2. Needle v1 stays in MEM1 when local routing is on. Other .bin files stay on SD until a swap." }
    ],
    bridge: [
      { id: "setup", title: "Bridge setup", path: "SD:/wai/config.ini", kind: "Config", body: "Bridge is off in this sample. Write [bridge] ip for the LAN PC or Jetson. Keep the Wii address as <WII_LAN_IP> in notes. Port 4310." },
      { id: "voice", title: "Voice path", path: "SD:/wai/audio or USB mic", kind: "Config", body: "USB Audio Class 1 mic, or a WAV in SD:/wai/audio. Hold B in chat after the bridge answers. Needle 3, Whistle, and Mirage run on that host." },
      { id: "ini", title: "config.ini", path: "SD:/wai/config.ini", kind: "Config", body: "[bridge] ip and port. [needle] layers, tau, local. local=tools loads Needle v1 at boot and runs it on the Tools screen." }
    ],
    models: [
      { id: "minueza", title: "model.bin", path: "SD:/apps/wiillama/model.bin", kind: "Model", body: "Minueza-32M chat weights. Loaded into MEM2 at boot when this file is present. Generation waits for a chat prompt." },
      { id: "stories", title: "stories15M.bin", path: "SD:/apps/wiillama/stories15M.bin", kind: "Model", body: "Story model. Discovered at boot by a 52-byte header read. Weights enter RAM only if this slot is activated." },
      { id: "k260", title: "stories260K", path: "built into boot.dol", kind: "Model", body: "Fallback story model inside the DOL. Loaded only when no SD model activates." },
      { id: "needle", title: "needle_v1_q4.wnl", path: "SD:/wai/models/needle_v1_q4.wnl", kind: "Model", body: "Needle v1 int4. Loaded into MEM1 at boot when [needle] local is tools or always. A tool request starts the local select." }
    ]
  };

  function itemById(id) {
    var keys = Object.keys(catalog);
    for (var i = 0; i < keys.length; i++) {
      var list = catalog[keys[i]];
      for (var j = 0; j < list.length; j++) if (list[j].id === id) return { folder: keys[i], item: list[j] };
    }
    return null;
  }

  function shortName(title) {
    return title.replace(".md", "").replace(".png", "").replace(".bmp", "").replace(".wav", "").replace(".bin", "").replace(".wnl", "").replace(".ini", "");
  }

  function recordHtml(item, emptyVision) {
    if (emptyVision) {
      return "<h3>Vision</h3><p class='ov-path'>SD:/wai/images</p><div class='ov-empty'>No picture is open. RAM holds no pixels. Point at a PNG or BMP, then press A. If the folder is empty, copy a picture to the card and open Images again.</div>";
    }
    var extra = item.preview ? "<div class='ov-thumb'>" + item.preview + "</div>" : "";
    var setup = item.kind === "Config" ? "<div class='ov-setup'>No keyboard needed: D-pad to this record, A to keep it open, B to leave. USB keys remain optional.</div>" : "";
    return "<h3>" + item.title + "</h3><p class='ov-kind'>" + item.kind + "</p><p class='ov-path'>" + item.path + "</p>" + extra + "<p>" + item.body + "</p><p>Only this record is in RAM. The rest of the catalog stays on SD.</p>" + setup;
  }

  function fitScreens() {
    root.querySelectorAll(".ov-fit").forEach(function (fit) {
      var screen = fit.querySelector(".ov-screen");
      if (!screen) return;
      var w = fit.clientWidth || 640;
      var scale = Math.min(1, w / 640);
      screen.style.transform = "scale(" + scale + ")";
      fit.style.height = Math.round(480 * scale) + "px";
    });
  }

  var consoleTree = document.getElementById("ov-console-tree");
  var consoleDoc = document.getElementById("ov-console-doc");
  var consoleRam = document.getElementById("ov-console-ram");
  var consoleHead = document.getElementById("ov-console-head");
  var nowEl = document.getElementById("ov-now");
  var consoleFolder = "notes";
  var consoleOpen = "note-1";

  function renderConsoleTree() {
    consoleTree.textContent = "";
    var rootLabel = document.createElement("div");
    rootLabel.className = "ov-root";
    rootLabel.textContent = "SD:/wai";
    consoleTree.appendChild(rootLabel);
    folders.forEach(function (folder) {
      var b = document.createElement("button");
      b.type = "button";
      b.setAttribute("data-folder", folder);
      b.textContent = folder + "/";
      if (folder === consoleFolder && !consoleOpen) b.classList.add("is-on");
      b.addEventListener("click", function () { openConsoleFolder(folder); });
      consoleTree.appendChild(b);
      if (folder === consoleFolder) {
        catalog[folder].forEach(function (item) {
          var f = document.createElement("button");
          f.type = "button";
          f.className = "ov-file";
          f.setAttribute("data-id", item.id);
          f.textContent = item.title;
          if (item.id === consoleOpen) f.classList.add("is-on");
          f.addEventListener("click", function () { openConsoleItem(item.id); });
          consoleTree.appendChild(f);
        });
      }
    });
  }

  function setNow(folder, title) {
    nowEl.textContent = title ? ("Showing " + folder + " / " + title) : ("Showing " + folder + " / none");
  }

  function openConsoleFolder(folder) {
    consoleFolder = folder;
    var list = catalog[folder];
    if (!list.length) {
      consoleOpen = null;
      consoleDoc.innerHTML = recordHtml(null, folder === "images");
      consoleRam.textContent = "none";
      consoleHead.textContent = "RAM EMPTY";
      setNow(folder, null);
      renderConsoleTree();
      return;
    }
    openConsoleItem(list[0].id);
  }

  function openConsoleItem(id) {
    var hit = itemById(id);
    if (!hit) return;
    consoleFolder = hit.folder;
    consoleOpen = id;
    consoleDoc.innerHTML = recordHtml(hit.item, false);
    consoleRam.textContent = shortName(hit.item.title);
    consoleHead.textContent = "RAM 1 ITEM";
    setNow(hit.folder, hit.item.title);
    renderConsoleTree();
  }

  openConsoleItem("note-1");

  var ledgerCol = "notes";
  var ledgerList = document.getElementById("ov-ledger-list");
  var ledgerDoc = document.getElementById("ov-ledger-doc");
  function fillLedger(col, openId) {
    ledgerCol = col;
    root.querySelectorAll("[data-col]").forEach(function (b) {
      b.classList.toggle("is-on", b.getAttribute("data-col") === col);
    });
    ledgerList.innerHTML = "";
    catalog[col].forEach(function (item, i) {
      var b = document.createElement("button");
      b.type = "button";
      b.textContent = item.title;
      var selected = openId ? item.id === openId : i === 0;
      if (selected) b.classList.add("is-on");
      b.addEventListener("click", function () {
        ledgerList.querySelectorAll("button").forEach(function (n) { n.classList.remove("is-on"); });
        b.classList.add("is-on");
        ledgerDoc.innerHTML = recordHtml(item, false);
      });
      ledgerList.appendChild(b);
    });
    var openItem = openId ? itemById(openId) : null;
    ledgerDoc.innerHTML = recordHtml(openItem ? openItem.item : catalog[col][0], false);
  }
  root.querySelectorAll("[data-col]").forEach(function (btn) {
    btn.addEventListener("click", function () { fillLedger(btn.getAttribute("data-col"), null); });
  });
  fillLedger("notes", "note-1");

  var dockDoc = document.getElementById("ov-dock-doc");
  var dockRam = document.getElementById("ov-dock-ram");
  var dockIndex = document.getElementById("ov-dock-index");
  function openDock(id) {
    dockIndex.querySelectorAll("button").forEach(function (b) {
      b.classList.toggle("is-on", b.getAttribute("data-id") === id);
    });
    var hit = itemById(id);
    if (!hit) return;
    dockDoc.innerHTML = recordHtml(hit.item, false);
    dockRam.textContent = "RAM " + hit.item.title;
  }
  folders.forEach(function (folder) {
    var g = document.createElement("div");
    g.className = "ov-group";
    g.textContent = folder;
    dockIndex.appendChild(g);
    catalog[folder].forEach(function (item) {
      var b = document.createElement("button");
      b.type = "button";
      b.setAttribute("data-id", item.id);
      b.textContent = item.title;
      b.addEventListener("click", function () { openDock(item.id); });
      dockIndex.appendChild(b);
    });
  });
  openDock("note-1");

  root.querySelectorAll("[role=tab]").forEach(function (tab) {
    tab.addEventListener("click", function () {
      root.querySelectorAll("[role=tab]").forEach(function (t) {
        t.setAttribute("aria-selected", t === tab ? "true" : "false");
      });
      root.querySelectorAll("[role=tabpanel]").forEach(function (p) {
        p.hidden = p.getAttribute("aria-labelledby") !== tab.id;
      });
      fitScreens();
    });
  });

  fitScreens();
  window.addEventListener("resize", fitScreens);
})();
