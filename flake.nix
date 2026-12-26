{
  description = "logos-chat-ui v2 — Sandboxed Qt-free C++20 chat_ui_backend + authentic upstream QML UI (.lgx v1) for Logos Basecamp";

  inputs = {
    logos-sdk-common.url = "github:logos-co/logos-sdk-common/acbae8c170d7485008c27a725edd342b4a0fde24";
    # [G1280, B2-C1] logos-sdk-cpp provides `logos-cpp-gen schema` required by `mkLogosAppLgxPackage`
    # to stage canonical `<view>/backend.schema.cbor` alongside `<view>/backend.lcnbd`.
    logos-sdk-cpp = {
      url = "github:logos-co/logos-sdk-cpp/005e104b90bec30406f40e2687e7aef055a031af";
      inputs.logos-sdk-common.follows = "logos-sdk-common";
    };
    logos-core-nim = {
      url = "github:logos-co/logos-core-nim/e35ac5bf049ae93f2849d9071311e5ae782f1665";
      inputs.logos-sdk-common.follows = "logos-sdk-common";
    };
    logos-view-module = {
      url = "github:logos-co/logos-view-module/logos-core-nim";
      flake = false;
    };
    logos-view-module-runtime = {
      url = "github:logos-co/logos-view-module-runtime/logos-core-nim";
      flake = false;
    };
    # [G1035; Fable's design-system input decision D1-D5] Logos.Theme, Logos.Controls and Logos.Icons
    # as QML source, for the checks only: T2 over the views, and the QML tests that load them. No
    # package derivation names it, so it changes nothing that ships.
    #
    # The checks run the views on this QML source with no C++, so only the Dark theme exists, and
    # ThemeRegistry and ItemSizing do not; Basecamp runs the compiled modules, with both. The known
    # spot: DevToolsPanel.qml uses LogosTabBar, whose sizing calls ItemSizing when its tabs are
    # crowded (LogosTabBar.qml l.150), and from source that call throws; the tests keep the tab bar
    # wide enough.
    #
    # Re-pinned together with logos-view-module-runtime, to the revs of the Basecamp chat-ui is
    # tested with (D5). Nothing checks that; a stale pin cannot change what ships, only what the lint
    # and the tests judge against.
    logos-design-system = {
      url = "github:logos-co/logos-design-system/3f21d345bf717a2cd6dd8fc13b2a606e599dbb7a";
      flake = false;
    };
    logos-module-builder = {
      url = "github:logos-co/logos-module-builder/3675b41531c641433eb9d1bb4b40f22e900faccb";
      inputs.logos-sdk-cpp.follows = "logos-sdk-cpp";
      inputs.logos-sdk-common.follows = "logos-sdk-common";
      inputs.logos-core-nim.follows = "logos-core-nim";
      inputs.logos-view-module-v2.follows = "logos-view-module";
      inputs.logos-view-module-runtime-v2.follows = "logos-view-module-runtime";
    };
    nixpkgs.follows = "logos-sdk-cpp/nixpkgs";
  };

  outputs =
    {
      self,
      nixpkgs,
      logos-sdk-common,
      logos-sdk-cpp,
      logos-core-nim,
      logos-view-module,
      logos-view-module-runtime,
      logos-design-system,
      logos-module-builder,
    }:
    let
      inherit (nixpkgs) lib;
      systems = [
        "aarch64-darwin"
        "x86_64-linux"
        "aarch64-linux"
      ];
      forAllSystems = f: lib.genAttrs systems f;

      perSystem =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
          isDarwin = pkgs.stdenv.hostPlatform.isDarwin;
          ext = if isDarwin then "dylib" else "so";
          stdenv = if isDarwin then pkgs.llvmPackages_21.stdenv else pkgs.gcc15Stdenv;

          lcnCommon = logos-sdk-common.packages.${system}.lcn-common;
          logosSdkCpp = logos-sdk-cpp.packages.${system}.logos-sdk-cpp;
          mkLogosUiLgxPackage = logos-module-builder.lib.mkLogosUiLgxPackageFor system;
          mkLogosAppLgxPackage = logos-module-builder.lib.mkLogosAppLgxPackageFor system;

          lcnUiModelCddl = "${logos-view-module}/contracts/lcn_ui_model.cddl";

          # [G1035; §6, §7] Logos.View's tools, from the view runtime input: logos-qt-gen (T2's types),
          # logos-qml-check (T1) and the Logos.Testing QML plugin (the QML tests).
          viewRuntime = import "${logos-view-module-runtime}/nix/default.nix" { inherit pkgs logosSdkCpp; };

          # [G1035; Fable's design-system input decision D1, D2] The design system's QML modules, as
          # source: the checks' import path. No package derivation names it.
          designSystemQml = "${logos-design-system}/src/qml";

          # chat_ui_backend's description, made here and not taken from the lgx package, so the QML
          # checks do not wait on the package's own steps [IMPL].
          chatUiDescribed = pkgs.runCommand "chat-ui-backend-described" { nativeBuildInputs = [ lcnCommon ]; } ''
            set -euo pipefail
            mkdir -p $out
            lcn-common describe --supporting:${lcnUiModelCddl} --out:$out ${./contracts/chat_ui_backend.cddl} >/dev/null
            test -s $out/chat_ui_backend.lcnbd
          '';

          # [§5 item 5, §7 T2] Logos.View's types for chat_ui_backend, for qmllint: Logos/View/{qmldir,
          # logos_view.qmltypes}. A contract the view runtime would refuse gets none.
          viewTypes = pkgs.runCommand "chat-ui-view-types" { nativeBuildInputs = [ viewRuntime ]; } ''
            set -euo pipefail
            logos-qt-gen ${chatUiDescribed}/chat_ui_backend.lcnbd --view --out-dir $out >/dev/null
            test -s $out/Logos/View/logos_view.qmltypes
          '';

          # Frozen `chat_module` v1 client headers + embedded `logos.schema_response` CBOR
          clientHeaders = pkgs.runCommand "chat-ui-client-headers"
            {
              nativeBuildInputs = [
                lcnCommon
                logosSdkCpp
                pkgs.python3
              ];
            }
            ''
              set -euo pipefail
              mkdir -p $out

              lcn-common describe --out:$out ${./contracts/external/chat_module.cddl}
              logos-cpp-gen render $out/chat_module.lcnbd --out:$out
              logos-cpp-gen client $out/chat_module.lcnbd --out:$out

              python3 - "$out/chat_module_types.h" "LOGOS_DOCUMENT_chat_ROOT" "$out/chat_module.root" <<'PY'
              import re, sys
              text = open(sys.argv[1]).read()
              prefix = sys.argv[2]
              words = [re.search(rf"#define {prefix}_{i} 0x([0-9a-fA-F]+)ULL", text).group(1).zfill(16) for i in range(4)]
              open(sys.argv[3], "w").write("".join(words).lower())
              PY

              python3 ${./tools/embed_schema_cbor.py} \
                ${./contracts/external/chat_module.cddl} \
                $out/chat_module_schema.hpp \
                --namespace chat_ui_schemas \
                --symbol kChatModuleSchemaCbor \
                --guard LOGOS_CHAT_UI_CHAT_MODULE_SCHEMA_HPP

              test -s $out/chat_module_client.hpp
              test -s $out/chat_module_schema.hpp
            '';

          # Canonical signed `.lgx` v1 package built via legacy `mkLogosUiLgxPackage` (kept until Phase 6 [D32])
          chatUiLgx = mkLogosUiLgxPackage {
            packageName = "logos-chat-ui";
            version = "0.4.0";
            src = ./.;
            moduleName = "chat_ui_backend";
            libName = "chat_ui_backend";
            contractFile = ./contracts/chat_ui_backend.cddl;
            supportFiles = [ lcnUiModelCddl ];
            qmlDir = ./src/qml;
            iconsDir = ./src/icons;
            appMeta = {
              display_name = "Chat";
              description = "Logos Chat UI for Logos Basecamp on logos-core-nim";
              category = "messaging";
              main_qml = "Main.qml";
              icon = "messages-square.png";
              backend_module = "chat_ui_backend";
              intent_actions = [ ];
              min_basecamp_version = "2.0.0";
            };
            cmakeFlags = [
              "-DLOGOS_CLIENTS_DIR=${clientHeaders}"
            ];
            devSign = true;
            runConform = true;
          };

          # [G1280, G1281, B2-C1, G1035] Qt6-free multi-module `qt-host.presentation.1` `.lgx` package
          # (`chat_ui_backend` + `chat_ui_view`), built via `mkLogosAppLgxPackage`.
          # Chat's 5 `_sensitive` marked-text methods stay in-app per [G1035] (zero `consent_prompt` migration).
          chatAppLgx = mkLogosAppLgxPackage {
            packageName = "logos-chat-ui";
            version = "0.4.0";
            src = ./.;
            moduleName = "chat_ui_backend";
            libName = "chat_ui_backend";
            contractFile = ./contracts/chat_ui_backend.cddl;
            supportFiles = [ lcnUiModelCddl ];
            viewModuleName = "chat_ui_view";
            qmlDir = ./src/qml;
            iconsDir = ./src/icons;
            entry = "Main.qml";
            title = "Chat";
            icon = "messages-square.png";
            cmakeFlags = [
              "-DLOGOS_CLIENTS_DIR=${clientHeaders}"
            ];
            devSign = true;
            runConform = true;
          };

          contractRoot = pkgs.runCommand "chat-ui-backend-root" { nativeBuildInputs = [ pkgs.python3 ]; } ''
            mkdir -p $out
            python3 - "${chatUiLgx.generated}/chat_ui_backend_types.h" "LOGOS_DOCUMENT_chat_ui_ROOT" "$out/chat_ui_backend.root" <<'PY'
            import re, sys
            text = open(sys.argv[1]).read()
            prefix = sys.argv[2]
            words = [re.search(rf"#define {prefix}_{i} 0x([0-9a-fA-F]+)ULL", text).group(1).zfill(16) for i in range(4)]
            open(sys.argv[3], "w").write("".join(words).lower())
            PY
          '';

          # Comprehensive C++20 unit + C ABI contract test suite
          unitTests = stdenv.mkDerivation {
            name = "chat-ui-backend-tests";
            dontUnpack = true;
            buildPhase = ''
              set -eo pipefail
              c++ -std=c++20 -O2 -fvisibility=hidden -Wall -Wextra -Wpedantic -Werror -pthread \
                -I${./src} \
                -I${logosSdkCpp}/include \
                -I${logos-view-module}/include \
                -I${chatUiLgx.generated} \
                -I${clientHeaders} \
                -o test_chat_ui_backend \
                ${./tests/cpp/test_chat_ui_backend.cpp} \
                ${./src/chat_utils.cpp} \
                ${./src/chat_ui_engine.cpp} \
                ${lib.optionalString (!isDarwin) "-ldl"}
              ./test_chat_ui_backend "${chatUiLgx}/lib/libchat_ui_backend.${ext}" | tee report.txt
              grep -q 'CHAT_UI_BACKEND_TESTS_OK' report.txt

              # The route to chat_module, kept over its end, against a Runtime Control that the test drives.
              cp ${./tests/cpp/route_lease_mock.hpp} route_lease_mock.hpp
              c++ -std=c++20 -O2 -fvisibility=hidden -Wall -Wextra -Wpedantic -Werror -pthread \
                -I. \
                -I${./src} \
                -I${logosSdkCpp}/include \
                -I${logos-view-module}/include \
                -I${chatUiLgx.generated} \
                -I${clientHeaders} \
                -o test_chat_route \
                ${./tests/cpp/test_chat_route.cpp} \
                ${./src/logos_chat_client.cpp} \
                ${./src/chat_utils.cpp} \
                ${./src/chat_ui_engine.cpp}
              ./test_chat_route | tee route-report.txt
              grep -q 'CHAT_ROUTE_TESTS_OK' route-report.txt
            '';
            installPhase = ''
              mkdir -p $out
              cp report.txt $out/
            '';
          };

          # QML syntax check across all flattened QML files (ensuring zero parse/syntax errors)
          qmlSyntaxCheck = pkgs.runCommand "chat-ui-qml-syntax-check"
            {
              nativeBuildInputs = [ pkgs.qt6.qtdeclarative ];
            }
            ''
              set -euo pipefail
              mkdir -p $out
              # Run qmllint checking syntax & internal references (host-provided Logos.* modules
              # are resolved at Basecamp runtime, so ignore import/unqualified/missing-property).
              qmllint \
                -I "${chatUiLgx}/qmltypes" \
                -I "${pkgs.qt6.qtdeclarative}/lib/qt-6/qml" \
                --import disable \
                --unqualified disable \
                --missing-property disable \
                --missing-type disable \
                --unresolved-alias disable \
                --incompatible-type disable \
                --read-only-property disable \
                --non-list-property disable \
                --signal-handler-parameters disable \
                --unused-imports disable \
                ${./src/qml}/*.qml 2>&1 | tee "$out/qmllint.txt"
              echo "PASSED chat-ui-qml-syntax-check" | tee -a "$out/qmllint.txt"
            '';

          # [G1035; Fable C6] Text a person wrote stays in memory: the view neither logs nor stores,
          # and the backend writes no file. The script checks its own rules first.
          noStoredTextCheck = pkgs.runCommand "chat-ui-no-stored-text-check"
            {
              nativeBuildInputs = [ pkgs.python3 ];
            }
            ''
              set -euo pipefail
              mkdir -p $out
              python3 ${./tools/check_no_stored_text.py} --self-test | tee "$out/report.txt"
              python3 ${./tools/check_no_stored_text.py} ${./src} | tee -a "$out/report.txt"
            '';

          qtDeclarative = pkgs.qt6.qtdeclarative;

          # [G1035; §7 T1; G1281] `lcn-view-kit`'s `logos-qml-check` over the app's QML and JS:
          # no `logos` identifier, no forbidden imports/types, no `Popup.Window`, nothing the view
          # host refuses; the test QML, the scenes and the components' tests stay checked under
          # `viewRuntime`'s `logos-qml-check --tests` (which allows relative `../../src/qml` test imports).
          # The control: a planted `logos.module(…)` in a copy is reported by `lcn-view-kit`, and
          # nothing else is.
          qmlCheck = pkgs.runCommand "chat-ui-qml-check" { } ''
            set -euo pipefail
            mkdir -p $out
            ${chatAppLgx.lcnViewKit}/bin/logos-qml-check ${./src/qml}
            echo "src/qml (lcn-view-kit): no findings" | tee "$out/report.txt"
            for d in ${./tests/view} ${./tests/scenes} ${./tests/qml}; do
              ${viewRuntime}/bin/logos-qml-check --tests "$d"
            done
            echo "tests/view, tests/scenes, tests/qml (--tests): no findings" | tee -a "$out/report.txt"
            cp -R ${./src/qml} control
            chmod -R u+w control
            printf '%s\n' 'import QtQuick' 'QtObject {' '    readonly property var backend: logos.module("chat_ui_backend")' '}' > control/Planted.qml
            if ${chatAppLgx.lcnViewKit}/bin/logos-qml-check control > control.log 2>&1; then
              echo "qml-check: the planted logos.module(…) was not reported" >&2
              exit 1
            fi
            if ! grep -q 'Planted.qml:.*\[logos\]' control.log || grep '\[' control.log | grep -vq 'Planted.qml:'; then
              echo "qml-check: the control failed for another reason:" >&2
              cat control.log >&2
              exit 1
            fi
            echo "control: $(grep -c 'Planted.qml:' control.log) findings, all in the planted file" | tee -a "$out/report.txt"
            echo "PASSED chat-ui-qml-check" | tee -a "$out/report.txt"
          '';

          # [G1035; §7 T2; Fable's design-system input decision D4] qmllint over all of the app's QML,
          # against chat_ui_backend's Logos.View types and the design system's QML source, with
          # unqualified, missing-property and import as errors. The store stays the one reader of the
          # surface [§6]: no file that imports a design-system module may import Logos.View or read
          # Backend, which qmllint alone would allow. Two controls, each failing with an error that
          # names what was planted: Backend.chat_status in a copy of the store, and an unknown
          # property on a design-system control (a LogosText) in a copy of a view.
          qmlLint = pkgs.runCommand "chat-ui-qml-lint" { nativeBuildInputs = [ qtDeclarative ]; } ''
            set -euo pipefail
            mkdir -p $out
            cp -R ${./src/qml} qml
            chmod -R u+w qml
            views=0
            for f in qml/*.qml; do
              if grep -Eq '^import Logos\.(Theme|Controls|Icons|Layouts)' "$f"; then
                views=$((views + 1))
                if grep -Eq '^import Logos\.View|(^|[^A-Za-z0-9_.])Backend[[:space:]]*\.' "$f"; then
                  echo "qml-lint: $f reads Logos.View, which only the store does" >&2
                  exit 1
                fi
              fi
            done
            test "$views" -gt 0
            set -- -I ${qtDeclarative}/lib/qt-6/qml -I ${viewTypes} -I ${designSystemQml} --unqualified error --missing-property error --import error
            qmllint "$@" qml/*.qml 2>&1 | tee "$out/report.txt"
            echo "linted: $(ls qml/*.qml | wc -l | tr -d ' ') files, $views of them views on the design system; none reads Logos.View" | tee -a "$out/report.txt"

            cp -R qml control
            sed -i 's/Backend\.chatStatus/Backend.chat_status/' control/ChatStore.qml
            grep -q 'Backend\.chat_status' control/ChatStore.qml
            if qmllint "$@" control/ChatStore.qml > control.log 2>&1; then
              echo "qml-lint: Backend.chat_status passed qmllint" >&2
              exit 1
            fi
            if ! grep -q 'chat_status' control.log; then
              echo "qml-lint: the store's control failed for another reason:" >&2
              cat control.log >&2
              exit 1
            fi
            echo "control: Backend.chat_status refused" | tee -a "$out/report.txt"

            sed -i 's/^\( *\)objectName: "previewLabel"$/&\n\1plantedUnknownProperty: 1/' control/ConversationDelegate.qml
            grep -q 'plantedUnknownProperty: 1' control/ConversationDelegate.qml
            if qmllint "$@" control/ConversationDelegate.qml > control-view.log 2>&1; then
              echo "qml-lint: the unknown property on LogosText passed qmllint" >&2
              exit 1
            fi
            if ! grep -q 'plantedUnknownProperty.*missing-property' control-view.log; then
              echo "qml-lint: the view's control failed for another reason:" >&2
              cat control-view.log >&2
              exit 1
            fi
            echo "control: an unknown property on a design-system control refused" | tee -a "$out/report.txt"
            echo "PASSED chat-ui-qml-lint" | tee -a "$out/report.txt"
          '';

          # [G1035; §5 item 7] The QML tests under Logos.Testing, a check per directory: a FakeBackend
          # built from chat_ui_backend's description, no daemon and no lgx package, the views on the
          # design system's QML source. The Controls style is Basic, the one Basecamp's view host sets
          # [IMPL]. W2's checks read every method of the contract from contract_methods.js, generated
          # here from the CDDL. Every test function a test file declares must have passed, so none is
          # lost unnoticed; `extra` adds what a directory's report must also show.
          qmlTestRun =
            name: dir: extra:
            pkgs.runCommand "chat-ui-${name}" { nativeBuildInputs = [ qtDeclarative ]; } ''
              set -euo pipefail
              mkdir -p $out work/src work/tests
              cp -R ${./src/qml} work/src/qml
              cp -R ${./tests/view} work/tests/view
              ${lib.optionalString (dir != "view") "cp -R ${./tests + "/${dir}"} work/tests/${dir}"}
              chmod -R u+w work
              cp ${chatUiDescribed}/chat_ui_backend.lcnbd work/tests/view/
              methods=$(grep -oE '^chat_ui\.[a-z_]+_(request|response)' ${./contracts/chat_ui_backend.cddl} \
                | sed -E 's/^chat_ui\.//; s/_(request|response)$//' | sort -u | sed 's/.*/"&"/' | paste -sd, -)
              test -n "$methods"
              {
                echo '.pragma library'
                echo '// Generated from contracts/chat_ui_backend.cddl: each method by its wire name.'
                echo "var methods = [$methods];"
              } > work/tests/view/contract_methods.js
              export QT_QPA_PLATFORM=offscreen
              export QT_QUICK_CONTROLS_STYLE=Basic
              export QML_IMPORT_PATH=${qtDeclarative}/lib/qt-6/qml
              export QT_PLUGIN_PATH=${pkgs.qt6.qtbase}/lib/qt-6/plugins
              export HOME=$TMPDIR
              qmltestrunner -platform offscreen -import ${viewRuntime}/lib/qt-6/qml -import ${designSystemQml} \
                -input work/tests/${dir} 2>&1 | tee "$out/report.txt"
              grep -Eq '^Totals: [0-9]+ passed, 0 failed' "$out/report.txt"
              for f in work/tests/${dir}/tst_*.qml; do
                for t in $(grep -oE 'function test_[A-Za-z0-9_]+' "$f" | sed 's/^function //' | grep -v '_data$' || true); do
                  if ! grep -Eq "^PASS +: qmltestrunner::[^:]+::$t\(" "$out/report.txt"; then
                    echo "${name}: $t, in $f, did not pass" >&2
                    exit 1
                  fi
                done
              done
              ${extra}
              grep '^Totals:' "$out/report.txt" | sed 's/^/${name}: /' > "$out/summary.txt"
            '';

          # The store's tests, W2's two halves with their controls, and the views when a send is
          # never answered.
          qmlTests = qmlTestRun "qml-tests" "view" ''
            grep -q '^PASS .*W2Control::test_theCheckCatchesALeak()' "$out/report.txt"
            grep -q '^PASS .*ViewsControl::test_theCheckCatchesALeakingView()' "$out/report.txt"
          '';

          # The scenes, the view in each of its states, each asserting what it shows; a scene runs its
          # one test function from Scene.qml.
          qmlScenes = qmlTestRun "qml-scenes" "scenes" ''
            scenes=$(ls work/tests/scenes/tst_*.qml | wc -l)
            test "$scenes" -gt 0
            test "$(grep -cE '^PASS +: qmltestrunner::[^:]+::test_scene\(\)' "$out/report.txt")" -eq "$scenes"
          '';

          # The components, each on its own with mock rows.
          qmlComponents = qmlTestRun "qml-components" "qml" "";

          lgxVerifyCheck = pkgs.runCommand "chat-ui-lgx-verify-check" { } ''
            set -euo pipefail
            mkdir -p $out
            test -s "${chatUiLgx}/logos-chat-ui-0.4.0.lgx"
            test -s "${chatUiLgx}/verify-report.txt"
            test -s "${chatUiLgx}/conform-report.txt"
            test -s "${chatUiLgx}/qmltypes/chat_ui_backend.qmltypes"
            test -s "${chatUiLgx}/qmltypes/qmldir"
            grep -q 'package: logos-chat-ui 0.4.0' "${chatUiLgx}/verify-report.txt"
            grep -q 'module: chat_ui_backend' "${chatUiLgx}/verify-report.txt"
            grep -q 'name: "ChatUiBackendReplica"' "${chatUiLgx}/qmltypes/chat_ui_backend.qmltypes"
            grep -q 'name: "ChatUiBackendConversationsListModel"' "${chatUiLgx}/qmltypes/chat_ui_backend.qmltypes"
            grep -q 'name: "ChatUiBackendMessagesListModel"' "${chatUiLgx}/qmltypes/chat_ui_backend.qmltypes"
            grep -q 'name: "ChatUiBackendMembersListModel"' "${chatUiLgx}/qmltypes/chat_ui_backend.qmltypes"
            {
              echo "chat_ui_backend.root: $(cat ${contractRoot}/chat_ui_backend.root)"
              echo "chat_module.root: $(cat ${clientHeaders}/chat_module.root)"
              cat "${chatUiLgx}/verify-report.txt"
              echo "---"
              cat "${chatUiLgx}/conform-report.txt"
              echo "PASSED chat-ui-lgx-verify-check"
            } | tee "$out/report.txt"
          '';
          # [G1280, B2-C1] Verify multi-module `qt-host.presentation.1` `.lgx` package (`chat_ui_backend` + `chat_ui_view`)
          appLgxVerifyCheck = pkgs.runCommand "chat-ui-app-lgx-verify-check"
            {
              nativeBuildInputs = [
                chatAppLgx.lcnViewKit
                chatAppLgx.lcnViewStub
                pkgs.b3sum
              ];
            }
            ''
              set -euo pipefail
              mkdir -p $out
              test -s "${chatAppLgx}/logos-chat-ui-0.4.0.lgx"
              test -s "${chatAppLgx}/verify-report.txt"
              test -s "${chatAppLgx}/conform-report.txt"
              grep -q 'package: logos-chat-ui 0.4.0' "${chatAppLgx}/verify-report.txt"
              grep -q 'module: chat_ui_backend' "${chatAppLgx}/verify-report.txt"
              grep -q 'module: chat_ui_view' "${chatAppLgx}/verify-report.txt"
              ! grep -q '^\[FAIL\]' "${chatAppLgx}/conform-report.txt"

              vdir="$(find "${chatAppLgx}/staged/variants" -mindepth 1 -maxdepth 1 -type d | head -n 1)"
              vid="$(basename "$vdir")"
              case "$vid" in
                linux-x86_64) stubPlat="linux-x86_64"; stubExt="so" ;;
                linux-aarch64) stubPlat="linux-aarch64"; stubExt="so" ;;
                darwin-aarch64) stubPlat="darwin-arm64"; stubExt="dylib" ;;
                *) echo "unexpected variant id: $vid" >&2; exit 1 ;;
              esac

              # Verify untouched format-1 stub digest [STUB-FORMAT.md §6.1].
              want="$(lcn-viewstub digest --format 1 --platform "$stubPlat" chat_ui_view)"
              got="$(b3sum --no-names "$vdir/lib/libchat_ui_view.view.$stubExt")"
              [ "$want" = "$got" ] || { echo "stub digest mismatch: $got != $want" >&2; exit 1; }

              # Verify mandatory B2-C1 backend descriptor + schema response inside `chat_ui_view/`.
              cmp "$vdir/chat_ui_view/backend.lcnbd" "${chatAppLgx.generated}/chat_ui_backend.lcnbd"
              cmp "$vdir/chat_ui_view/backend.schema.cbor" "${chatAppLgx.generated}/chat_ui_backend.schema.cbor"
              test -f "$vdir/chat_ui_view/Main.qml"
              test -f "$vdir/chat_ui_view/messages-square.png"
              test -f "$vdir/chat_ui_view/view.cbor"

              # Re-verify staged view directory via `lcn-view-kit`'s `logos-qml-check --view-dir`.
              logos-qml-check --view-dir "$vdir/chat_ui_view"

              {
                echo "variant: $vid"
                echo "stub_digest: $got"
                cat "${chatAppLgx}/verify-report.txt"
                echo "---"
                cat "${chatAppLgx}/conform-report.txt"
                echo "PASSED chat-ui-app-lgx-verify-check"
              } | tee "$out/report.txt"
            '';
        in
        {
          packages = {
            logos-chat-ui = chatUiLgx;
            ui-lgx = chatUiLgx;
            app-lgx = chatAppLgx;
            default = chatUiLgx;
            inherit clientHeaders contractRoot viewTypes;
          };
          checks = {
            lgx-verify = lgxVerifyCheck;
            app-lgx-verify = appLgxVerifyCheck;
            lcn-conform = chatUiLgx.backendModule.conformCheck;
            unit-tests = unitTests;
            qml-syntax = qmlSyntaxCheck;
            no-stored-text = noStoredTextCheck;
            qml-check = qmlCheck;
            qml-lint = qmlLint;
            qml-tests = qmlTests;
            qml-scenes = qmlScenes;
            qml-components = qmlComponents;
            default = pkgs.runCommand "logos-chat-ui-all-checks" { } ''
              mkdir -p $out
              cat "${lgxVerifyCheck}/report.txt" > "$out/report.txt"
              cat "${appLgxVerifyCheck}/report.txt" >> "$out/report.txt"
              cat "${unitTests}/report.txt" >> "$out/report.txt"
              cat "${qmlSyntaxCheck}/qmllint.txt" >> "$out/report.txt"
              cat "${noStoredTextCheck}/report.txt" >> "$out/report.txt"
              cat "${qmlCheck}/report.txt" >> "$out/report.txt"
              cat "${qmlLint}/report.txt" >> "$out/report.txt"
              cat "${qmlTests}/report.txt" >> "$out/report.txt"
              cat "${qmlScenes}/report.txt" >> "$out/report.txt"
              cat "${qmlComponents}/report.txt" >> "$out/report.txt"
            '';
          };
        };

      bySystem = forAllSystems perSystem;
    in
    {
      packages = forAllSystems (s: bySystem.${s}.packages);
      checks = forAllSystems (s: bySystem.${s}.checks);
    };
}
