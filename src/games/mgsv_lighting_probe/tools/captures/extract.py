"""Read-only reads from one RenderDoc capture, driven by a task list.
Run by qrenderdoc --python with RDC_CAPTURE, RDC_PLAN (JSON task list) and RDC_OUT (folder) set.

Task kinds:
  {"kind": "constants", "eid": E, "stages": ["PS", "VS"], "tag": "name"}
      every bound constant block of those stages: raw bytes (hex) and named variables
  {"kind": "texture", "eid": E, "resource": "2166", "tag": "name", "mip": 0, "slice": 0}
      raw subresource bytes to <tag>.bin, described in the manifest
  {"kind": "state", "eid": E, "tag": "name"}
      D3D11 depth-stencil, rasterizer, viewports, scissors, bound resources of every stage
  {"kind": "disassembly", "eid": E, "stage": "VS", "tag": "name"}
      shader disassembly text to <tag>.txt
"""
import json
import os
import sys
import traceback
from pathlib import Path

import renderdoc as rd

CAPTURE = Path(os.environ["RDC_CAPTURE"])
PLAN = json.loads(Path(os.environ["RDC_PLAN"]).read_text(encoding="utf8"))
OUT = Path(os.environ["RDC_OUT"])
OUT.mkdir(parents=True, exist_ok=True)
STAGES = {"VS": rd.ShaderStage.Vertex, "HS": rd.ShaderStage.Hull, "DS": rd.ShaderStage.Domain, "GS": rd.ShaderStage.Geometry,
          "PS": rd.ShaderStage.Pixel, "CS": rd.ShaderStage.Compute}


def variables(items):
    rows = []
    for v in items:
        row = {"name": v.name, "rows": v.rows, "columns": v.columns}
        if len(v.members) > 0:
            row["members"] = variables(v.members)
        else:
            count = max(1, v.rows) * max(1, v.columns)
            row["f32"] = [v.value.f32v[i] for i in range(count)]
            row["u32"] = [v.value.u32v[i] for i in range(count)]
        rows.append(row)
    return rows


def constants(controller, task, textures):
    controller.SetFrameEvent(task["eid"], True)
    pipe = controller.GetPipelineState()
    result = {"eid": task["eid"], "stages": {}}
    for label in task.get("stages", ["PS"]):
        stage = STAGES[label]
        shader = pipe.GetShader(stage)
        if shader == rd.ResourceId.Null():
            continue
        reflection = pipe.GetShaderReflection(stage)
        blocks = []
        for used in pipe.GetConstantBlocks(stage):
            if used.descriptor.resource == rd.ResourceId.Null():
                continue
            definition = reflection.constantBlocks[used.access.index]
            size = definition.byteSize if definition.byteSize > 0 else used.descriptor.byteSize
            raw = bytes(controller.GetBufferData(used.descriptor.resource, used.descriptor.byteOffset, size))
            try:
                named = variables(controller.GetCBufferVariableContents(pipe.GetGraphicsPipelineObject() if label != "CS" else pipe.GetComputePipelineObject(), shader, stage,
                                                                         pipe.GetShaderEntryPoint(stage), used.access.index, used.descriptor.resource,
                                                                         used.descriptor.byteOffset, size))
            except Exception:
                named = {"error": traceback.format_exc()}
            blocks.append({"bind": definition.fixedBindNumber, "name": definition.name, "bytes": size, "resource": str(used.descriptor.resource),
                           "offset": used.descriptor.byteOffset, "hex": raw.hex(), "variables": named})
        srvs = []
        for used in pipe.GetReadOnlyResources(stage):
            if used.access.staticallyUnused or used.descriptor.resource == rd.ResourceId.Null():
                continue
            definition = reflection.readOnlyResources[used.access.index]
            srvs.append({"bind": definition.fixedBindNumber, "name": definition.name, "resource": str(used.descriptor.resource),
                         "format": used.descriptor.format.Name(), "texture": textures.get(str(used.descriptor.resource))})
        result["stages"][label] = {"shader": str(shader), "constants": blocks, "srvs": srvs,
                                   "inputs": [{"name": s.semanticName, "index": s.semanticIndex, "reg": s.regIndex, "type": str(s.varType), "count": s.compCount}
                                              for s in reflection.inputSignature]}
    return result


def texture(controller, task, textures):
    controller.SetFrameEvent(task["eid"], True)
    resource = None
    for t in controller.GetTextures():
        if str(t.resourceId) == "ResourceId::" + task["resource"]:
            resource = t
    if resource is None:
        raise RuntimeError("no texture " + task["resource"])
    data = bytes(controller.GetTextureData(resource.resourceId, rd.Subresource(task.get("mip", 0), task.get("slice", 0), 0)))
    (OUT / (task["tag"] + ".bin")).write_bytes(data)
    return {"eid": task["eid"], "resource": task["resource"], "file": task["tag"] + ".bin", "bytes": len(data), "format": resource.format.Name(),
            "width": max(1, resource.width >> task.get("mip", 0)), "height": max(1, resource.height >> task.get("mip", 0)),
            "depth": resource.depth, "mips": resource.mips, "arrays": resource.arraysize}


def state(controller, task, textures):
    controller.SetFrameEvent(task["eid"], True)
    native = controller.GetD3D11PipelineState()
    om = native.outputMerger
    ds = om.depthStencilState
    face = lambda f: {"function": str(f.function), "pass": str(f.passOperation), "fail": str(f.failOperation), "depth_fail": str(f.depthFailOperation),
                      "reference": f.reference, "compare_mask": f.compareMask, "write_mask": f.writeMask}
    rs = native.rasterizer.state
    result = {"eid": task["eid"],
              "depth_stencil": {"depth": ds.depthEnable, "writes": ds.depthWrites, "function": str(ds.depthFunction), "stencil": ds.stencilEnable,
                                "front": face(ds.frontFace), "back": face(ds.backFace)},
              "rasterizer": {"cull": str(rs.cullMode), "fill": str(rs.fillMode), "front_ccw": rs.frontCCW, "depth_bias": rs.depthBias,
                             "slope_bias": rs.slopeScaledDepthBias, "depth_clip": rs.depthClip, "scissor": rs.scissorEnable},
              "viewports": [[v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth] for v in native.rasterizer.viewports if v.enabled],
              "scissors": [[s.x, s.y, s.width, s.height] for s in native.rasterizer.scissors if s.enabled],
              "topology": str(native.inputAssembly.topology)}
    bs = om.blendState
    result["blend"] = {"independent": bs.independentBlend, "alpha_to_coverage": bs.alphaToCoverage, "factor": list(bs.blendFactor), "sample_mask": bs.sampleMask,
                       "targets": [{"enabled": b.enabled, "color": [str(b.colorBlend.source), str(b.colorBlend.destination), str(b.colorBlend.operation)],
                                    "alpha": [str(b.alphaBlend.source), str(b.alphaBlend.destination), str(b.alphaBlend.operation)], "write_mask": b.writeMask}
                                   for b in list(bs.blends)[:2]]}
    pipe = controller.GetPipelineState()
    shaders = {}
    for label, stage in STAGES.items():
        shader = pipe.GetShader(stage)
        if shader == rd.ResourceId.Null():
            continue
        reflection = pipe.GetShaderReflection(stage)
        srvs = []
        for used in pipe.GetReadOnlyResources(stage):
            if used.descriptor.resource == rd.ResourceId.Null():
                continue
            definition = reflection.readOnlyResources[used.access.index] if used.access.index < len(reflection.readOnlyResources) else None
            srvs.append({"bind": definition.fixedBindNumber if definition else None, "name": definition.name if definition else None,
                         "unused": bool(used.access.staticallyUnused), "resource": str(used.descriptor.resource), "format": used.descriptor.format.Name(),
                         "texture": textures.get(str(used.descriptor.resource))})
        shaders[label] = {"shader": str(shader), "srvs": srvs}
    result["shaders"] = shaders
    return result


def disassembly(controller, task, textures):
    controller.SetFrameEvent(task["eid"], True)
    pipe = controller.GetPipelineState()
    stage = STAGES[task["stage"]]
    reflection = pipe.GetShaderReflection(stage)
    targets = controller.GetDisassemblyTargets(True)
    text = controller.DisassembleShader(pipe.GetGraphicsPipelineObject(), reflection, targets[0])
    (OUT / (task["tag"] + ".txt")).write_text(text, encoding="utf8")
    return {"eid": task["eid"], "file": task["tag"] + ".txt", "target": targets[0]}


KINDS = {"constants": constants, "texture": texture, "state": state, "disassembly": disassembly}
capture = None
controller = None
code = 0
manifest = {"capture": str(CAPTURE), "results": {}}
try:
    capture = rd.OpenCaptureFile()
    status = capture.OpenFile(str(CAPTURE), "", None)
    if status != rd.ResultCode.Succeeded:
        raise RuntimeError(str(status))
    status, controller = capture.OpenCapture(rd.ReplayOptions(), None)
    if controller is None or status != rd.ResultCode.Succeeded:
        raise RuntimeError(str(status))
    textures = {str(t.resourceId): {"width": t.width, "height": t.height, "format": t.format.Name(), "mips": t.mips, "arrays": t.arraysize}
                for t in controller.GetTextures()}
    for task in sorted(PLAN, key=lambda t: t["eid"]):
        try:
            manifest["results"][task["tag"]] = KINDS[task["kind"]](controller, task, textures)
        except Exception:
            manifest["results"][task["tag"]] = {"error": traceback.format_exc()}
        (OUT / "manifest.json").write_text(json.dumps(manifest, indent=1), encoding="utf8")
except Exception:
    manifest["error"] = traceback.format_exc()
    code = 1
finally:
    if controller is not None:
        controller.Shutdown()
    if capture is not None:
        capture.Shutdown()
    (OUT / "manifest.json").write_text(json.dumps(manifest, indent=1), encoding="utf8")
sys.exit(code)
