/*
 * Copyright (c) 2026, jwaxy <jwaxy.is-a.dev>
 * Copyright (c) 2026, Anya Rihtarshich <vesui@proton.me>
 * Copyright (c) 2026, Pixel Brush <pixelbrush.dev>
 *
 * SPDX-License-Identifier: AGPL-3.0-only
 *
*/

#include "addon_impl.h"
#include "addon.h"
#include "base_structs.h"
#include "blocks.h"
#include "chunk.h"
#include "commands/command.h"
#include "commands/command_manager.h"
#include "entities/entity.h"
#include "entities/entity_hostile.h"
#include "entities/entity_item.h"
#include "entities/entity_mp_player.h"
#include "logger.h"
#include "logstream.h"
#include "networking/packets.h"
#include "numeric_structs.h"
#include "packet/handle_packet.h"
#include "player/player_session.h"
#include "player_conn/player_session_mp.h"
#include "server.h"
#include "tile_entities/tile_entity_chest.h"
#include "tile_entities/tile_entity_dispenser.h"
#include "tile_entities/tile_entity_furnace.h"
#include "version.h"
#include "world.h"
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>

static constexpr Addon* InternalGetAddon(const bp_api* _api) {
	return static_cast<Addon*>(_api->internal);
}

void LogInfo(const bp_api* _api, const char* _message) {
	Addon* addon = InternalGetAddon(_api);
	Logger::Info << "[" << addon->info.name << "] " << _message << "\n";
}

void LogWarning(const bp_api* _api, const char* _message) {
	Addon* addon = InternalGetAddon(_api);
	Logger::Warning << "[" << addon->info.name << "] " << _message << "\n";
}

void LogError(const bp_api* _api, const char* _message) {
	Addon* addon = InternalGetAddon(_api);
	Logger::Error << "[" << addon->info.name << "] " << _message << "\n";
}

int GetPlayerCount(const bp_api* _api) {
	Addon* addon = InternalGetAddon(_api);
	return addon->server->GetPlayers().size();
}

bp_player* GetPlayerAt(const bp_api* _api, int _index) {
	Addon* addon = InternalGetAddon(_api);
	const auto& players = addon->server->GetPlayers();

	if (_index < 0 || static_cast<size_t>(_index) >= players.size())
		return nullptr;

	const auto& player = players[size_t(_index)];
	if (!player)
		return nullptr;

	return reinterpret_cast<bp_player*>(player.get());
}

void ServerStop(const bp_api* _api, float _timeout) {
	if (!_api || !_api->internal)
		return;
	Addon* addon = InternalGetAddon(_api);
	if (!addon->server)
		return;
	addon->server->StopTimeout(_timeout);
}

double ServerGetTpsAverage(const bp_api* _api) {
	if (!_api || !_api->internal)
		return 0.0;
	Addon* addon = InternalGetAddon(_api);
	if (!addon->server)
		return 0.0;
	const double tps = addon->server->averageTickPerSecond.load();
	return tps > 0.0 ? tps : addon->server->GetTickRate();
}

double ServerGetMsptAverage(const bp_api* _api) {
	if (!_api || !_api->internal)
		return 0.0;
	Addon* addon = InternalGetAddon(_api);
	if (!addon->server)
		return 0.0;
	return addon->server->averageTickMs.load();
}

const char* ServerGetVersion() {
	return PROJECT_VERSION_FULL_STRING.data();
}

void PlayerSendMessage(bp_player* _player, const char* _message) {
	auto player = reinterpret_cast<PlayerSessionMP*>(_player);

	Packet::ChatMessage pak;
	pak.message = std::string(_message);
	pak.Serialize(player->stream);
}

void PlayerKick(const bp_api* _api, bp_player* _player, const char* _reason) {
	auto player = reinterpret_cast<PlayerSessionMP*>(_player);
	Addon* addon = InternalGetAddon(_api);
	addon->server->DisconnectPlayer(_reason, *player);
}

const char* PlayerGetUsername(bp_player* _player) {
	auto player = reinterpret_cast<PlayerSession*>(_player);
	return player->username.c_str();
}

bp_entity* PlayerGetEntity(bp_player* _player) {
	auto player = reinterpret_cast<PlayerSession*>(_player);
	return reinterpret_cast<bp_entity*>(player->entity.get());
}

bp_vec3 EntityGetPosition(bp_entity* _entity) {
	auto entity = reinterpret_cast<Entity*>(_entity);
	return { entity->position.x, entity->position.y, entity->position.z };
}

void EntitySetPosition(bp_entity* _entity, bp_vec3 _pos) {
	auto entity = reinterpret_cast<Entity*>(_entity);
	entity->Teleport({ _pos.x, _pos.y, _pos.z });
}

bp_world* EntityGetWorld(bp_entity* _entity) {
	auto entity = reinterpret_cast<Entity*>(_entity);
	return reinterpret_cast<bp_world*>(entity->world);
}

bp_player* EntityToPlayer(bp_entity* _entity) {
	// This code is just perfect
	auto entity = reinterpret_cast<Entity*>(_entity);
	if (auto player = dynamic_cast<EntityMPPlayer*>(entity)) {
		return reinterpret_cast<bp_player*>(player->session);
	}
	return nullptr;
}

bp_block GetBlock(bp_world* _world, bp_block_pos _pos) {
	auto world = reinterpret_cast<WorldManager*>(_world);
	Int3 blockPos{ _pos.x, _pos.y, _pos.z };
	auto id = world->GetBlockId(blockPos);
	auto meta = world->GetMetadata(blockPos);
	return bp_block{ .id = id, .meta = meta };
}

void SetBlock(bp_world* _world, bp_block_pos _pos, bp_block _block) {
	auto world = reinterpret_cast<WorldManager*>(_world);
	Int3 blockPos{ _pos.x, _pos.y, _pos.z };
	world->SetBlock(blockPos, Block{ .type = static_cast<BlockType>(_block.id), .data = _block.meta });
}

void SendBlockUpdate(bp_world* _world, bp_block_pos _pos, bp_block _block) {
	auto world = reinterpret_cast<WorldManager*>(_world);
	if (!world->onBlockUpdate)
		return;
	auto* chunk = world->GetChunkRaw({ _pos.x >> 4, _pos.z >> 4 });
	if (!chunk)
		return;
	Int3 local{ _pos.x & 15, _pos.y, _pos.z & 15 };
	world->onBlockUpdate(PendingBlock{ .block{ .type = static_cast<BlockType>(_block.id), .data = _block.meta },
	                                   .blockPos{ _pos.x, _pos.y, _pos.z },
	                                   .light{ chunk->GetBlockLight(local), chunk->GetSkyLight(local) } },
	                     chunk->cpos);
}

bp_world* ServerGetWorld(const bp_api* _api, int _dimension) {
	Addon* addon = InternalGetAddon(_api);
	return reinterpret_cast<bp_world*>(addon->server->GetWorldForDimension(Dimension(_dimension)));
}

bp_player* ServerAddPlayer(const bp_api* _api, const char* _username) {
	Addon* addon = InternalGetAddon(_api);
	return reinterpret_cast<bp_player*>(addon->server->AddPlayer(_username));
}

bool PlayerGetSlot(bp_player* _player, int _slot, bp_item_stack* _out) {
	auto player = reinterpret_cast<PlayerSession*>(_player);
	if (_slot < 0 || _slot >= player->inventory.GetSizeInventory())
		return false;
	*_out = AddonHelper::ToBpStack(player->inventory.GetStackInSlot(_slot));
	return true;
}

void PlayerSetSlot(bp_player* _player, int _slot, bp_item_stack _item) {
	auto player = reinterpret_cast<PlayerSession*>(_player);
	if (_slot < 0 || _slot >= player->inventory.GetSizeInventory())
		return;
	ItemStack stack{ _item.id, _item.count, _item.data };
	player->inventory.SetInventorySlotContents(_slot, _item.id > 0 && _item.count > 0 ? &stack : nullptr);
}

int PlayerGetHeldSlot(bp_player* _player) {
	return reinterpret_cast<PlayerSession*>(_player)->inventory.activeHotbarSlot;
}

bool PlayerDropItem(bp_player* _player, bp_item_stack _item) {
	auto player = reinterpret_cast<PlayerSession*>(_player);
	if (!player->entity)
		return false;
	return player->entity->DropItem(ItemStack{ _item.id, _item.count, _item.data });
}

static PlayerSessionMP* AddedPlayer(bp_player* _player) {
	auto session = reinterpret_cast<PlayerSessionMP*>(_player);
	if (!session->noConnection || session->connState != ConnectionState::Playing || !session->entity)
		return nullptr;
	return session;
}

bool PlayerMove(bp_player* _player, bp_vec3 _feet, float _yaw, float _pitch, bool _onGround) {
	auto session = AddedPlayer(_player);
	if (!session)
		return false;
	Packet::PlayerPositionAndRotation pkt;
	pkt.position = session->pendingTeleport.value_or(Vec3{ _feet.x, _feet.y, _feet.z });
	pkt.cameraY = pkt.position.y + PLAYER_EYE_HEIGHT;
	pkt.yaw = _yaw;
	pkt.pitch = _pitch;
	pkt.onGround = _onGround;
	HandlePacket::PlayerPositionAndRotation(pkt, *session, *session->server);
	return true;
}

bool PlayerDig(bp_player* _player, bp_block_pos _pos, int _face, int _status) {
	auto session = AddedPlayer(_player);
	if (!session)
		return false;
	Packet::MineBlock pkt;
	pkt.status = PacketData::MineStatus(_status);
	pkt.position = { _pos.x, int8_t(_pos.y), _pos.z };
	pkt.face = PacketData::FaceDirection(_face);
	HandlePacket::MineBlock(pkt, *session, *session->server->GetWorldForDimension(session->dimension), *session->server);
	return true;
}

bool PlayerUse(bp_player* _player, bp_block_pos _pos, int _face) {
	auto session = AddedPlayer(_player);
	if (!session)
		return false;
	Packet::PlaceBlock pkt;
	pkt.position = { _pos.x, int8_t(_pos.y), _pos.z };
	pkt.face = PacketData::FaceDirection(_face);
	if (auto held = session->inventory.GetHeldItem())
		pkt.item = *held;
	else
		pkt.item.id = -1;
	Server& server = *session->server;
	HandlePacket::PlaceBlock(pkt, *session, *server.GetWorldForDimension(session->dimension), server.gameRuntime,
	                         server);
	return true;
}

bool PlayerAttack(bp_player* _player, bp_entity* _target) {
	auto session = AddedPlayer(_player);
	if (!session || !_target)
		return false;
	Packet::InteractWithEntity pkt;
	pkt.sourceEntityId = session->entity->id;
	pkt.targetEntityId = reinterpret_cast<Entity*>(_target)->id;
	pkt.attack = true;
	HandlePacket::InteractWithEntity(pkt, *session, *session->server->GetWorldForDimension(session->dimension));
	return true;
}

bool PlayerSwing(bp_player* _player) {
	auto session = AddedPlayer(_player);
	if (!session)
		return false;
	Packet::Animation pkt;
	pkt.entityId = session->entity->id;
	pkt.animation = PacketData::Animation::PUNCH;
	HandlePacket::Animation(pkt, *session, *session->entityTracker);
	return true;
}

bool PlayerSetHeldSlot(bp_player* _player, int _slot) {
	auto session = AddedPlayer(_player);
	if (!session)
		return false;
	Packet::SetHotbarSlot pkt;
	pkt.slot = NetworkSlotId(_slot);
	HandlePacket::SetHotbarSlot(pkt, *session);
	return true;
}

bool PlayerRespawn(bp_player* _player) {
	auto session = AddedPlayer(_player);
	if (!session || session->entity->health > 0)
		return false;
	Packet::Respawn pkt;
	pkt.dimension = Dimension::Overworld;
	HandlePacket::Respawn(pkt, *session, *session->server);
	return true;
}

bool PlayerIsSleeping(bp_player* _player) {
	auto session = reinterpret_cast<PlayerSession*>(_player);
	return session->entity && session->entity->isSleeping;
}

bool PlayerLeaveBed(bp_player* _player) {
	auto session = AddedPlayer(_player);
	if (!session)
		return false;
	Packet::PlayerAction pkt;
	pkt.entityId = session->entity->id;
	pkt.action = PacketData::PlayerAction::STOP_SLEEPING;
	HandlePacket::PlayerAction(pkt, *session, *session->entityTracker);
	return true;
}

int32_t EntityGetId(bp_entity* _entity) {
	return reinterpret_cast<Entity*>(_entity)->id;
}

static_assert(BP_ENTITY_LIGHTNING_BOLT == int(EntityType::LIGHTNING_BOLT));

bp_entity_type EntityGetType(bp_entity* _entity) {
	return bp_entity_type(reinterpret_cast<Entity*>(_entity)->type);
}

bp_vec3 EntityGetVelocity(bp_entity* _entity) {
	auto entity = reinterpret_cast<Entity*>(_entity);
	return { entity->velocity.x, entity->velocity.y, entity->velocity.z };
}

int EntityGetHealth(bp_entity* _entity) {
	auto mobile = dynamic_cast<MobileEntity*>(reinterpret_cast<Entity*>(_entity));
	return mobile ? mobile->health : -1;
}

void EntitySetHealth(bp_entity* _entity, int _health) {
	if (auto mobile = dynamic_cast<MobileEntity*>(reinterpret_cast<Entity*>(_entity)))
		mobile->health = std::min(_health, mobile->maxHealth);
}

bool EntityDamage(bp_entity* _entity, bp_entity* _attacker, int _amount, bp_damage_type _type) {
	return reinterpret_cast<Entity*>(_entity)->AttackEntityFrom(reinterpret_cast<Entity*>(_attacker), _amount,
	                                                            DamageType(_type));
}

bp_entity* EntityGetTarget(bp_entity* _entity) {
	if (auto hostile = dynamic_cast<HostileEntity*>(reinterpret_cast<Entity*>(_entity)))
		return reinterpret_cast<bp_entity*>(hostile->attackTarget.lock().get());
	return nullptr;
}

bool EntityGetItem(bp_entity* _entity, bp_item_stack* _out) {
	auto item = dynamic_cast<ItemEntity*>(reinterpret_cast<Entity*>(_entity));
	if (!item)
		return false;
	*_out = AddonHelper::ToBpStack(&item->itemStack);
	return true;
}

int WorldGetDimension(bp_world* _world) {
	return int(reinterpret_cast<WorldManager*>(_world)->dimension->id);
}

int64_t WorldGetTime(bp_world* _world) {
	return int64_t(reinterpret_cast<WorldManager*>(_world)->elapsedTicks);
}

bool WorldIsChunkLoaded(bp_world* _world, int32_t _chunkX, int32_t _chunkZ) {
	return reinterpret_cast<WorldManager*>(_world)->GetChunkRaw({ _chunkX, _chunkZ }) != nullptr;
}

uint8_t WorldGetLight(bp_world* _world, bp_block_pos _pos) {
	auto* chunk = reinterpret_cast<WorldManager*>(_world)->GetChunkRaw({ _pos.x >> 4, _pos.z >> 4 });
	if (!chunk || _pos.y < 0 || _pos.y >= CHUNK_HEIGHT)
		return 0;
	Int3 local{ _pos.x & 15, _pos.y, _pos.z & 15 };
	return uint8_t(chunk->GetSkyLight(local) << 4 | chunk->GetBlockLight(local));
}

int WorldGetEntities(bp_world* _world, bp_entity** _out, int _max) {
	const auto& entities = reinterpret_cast<WorldManager*>(_world)->entityManager.entities;
	for (int i = 0; i < _max && size_t(i) < entities.size(); i++)
		_out[i] = reinterpret_cast<bp_entity*>(entities[size_t(i)].get());
	return int(entities.size());
}

bp_entity* WorldGetEntityById(bp_world* _world, int32_t _id) {
	auto entity = reinterpret_cast<WorldManager*>(_world)->entityManager.GetEntityByIdShared(_id);
	return reinterpret_cast<bp_entity*>(entity.get());
}

static Inventory* GetContainer(bp_world* _world, bp_block_pos _pos) {
	auto tileEntity = reinterpret_cast<WorldManager*>(_world)->GetTileEntity({ _pos.x, _pos.y, _pos.z });
	if (auto chest = dynamic_cast<TileEntityChest*>(tileEntity))
		return &chest->inventory;
	if (auto furnace = dynamic_cast<TileEntityFurnace*>(tileEntity))
		return &furnace->inventory;
	if (auto dispenser = dynamic_cast<TileEntityDispenser*>(tileEntity))
		return &dispenser->inventory;
	return nullptr;
}

bool WorldGetContainerSlot(bp_world* _world, bp_block_pos _pos, int _slot, bp_item_stack* _out) {
	auto inventory = GetContainer(_world, _pos);
	if (!inventory || _slot < 0 || _slot >= inventory->GetSizeInventory())
		return false;
	*_out = AddonHelper::ToBpStack(inventory->GetStackInSlot(_slot));
	return true;
}

bool WorldSetContainerSlot(bp_world* _world, bp_block_pos _pos, int _slot, bp_item_stack _item) {
	auto inventory = GetContainer(_world, _pos);
	if (!inventory || _slot < 0 || _slot >= inventory->GetSizeInventory())
		return false;
	ItemStack stack{ _item.id, _item.count, _item.data };
	inventory->SetInventorySlotContents(_slot, _item.id > 0 && _item.count > 0 ? &stack : nullptr);
	return true;
}

bool ExecuteCommand(const bp_api* _api, bp_player* _sender, const char* _command) noexcept {
	try {
		if (!_api || !_api->internal || !_command)
			return false;

		Addon* addon = InternalGetAddon(_api);
		if (!addon || !addon->server)
			return false;
		Server* server = addon->server;
		if (!server->CanExecuteCommands())
			return false;

		auto sender = reinterpret_cast<PlayerSessionMP*>(_sender);
		return server->ExecuteCommand(_command, sender);
	} catch (...) {
		return false;
	}
}

bp_cmd_node* MakeCommandNode(const char* _name, bp_cmd_node_type _type) {
	auto node = new bp_cmd_node();
	node->name = _name;
	// The ordering matches, we can cast directly
	node->type = static_cast<strategos::NodeType>(_type);
	return node;
}

bp_cmd_node* MakeIntegerCmdNode(const char* _name, int _min, int _max) {
	auto node = MakeCommandNode(_name, BP_CMD_INTEGER);
	node->settings = strategos::IntSettings{ _min, _max };
	return node;
}

bp_cmd_node* MakeFloatCmdNode(const char* _name, float _min, float _max) {
	auto node = MakeCommandNode(_name, BP_CMD_FLOAT);
	node->settings = strategos::FloatSettings{ _min, _max };
	return node;
}

bp_cmd_node* MakeEnumCmdNode(const char* _name, const char* _values[]) {
	auto node = MakeCommandNode(_name, BP_CMD_ENUM);
	std::vector<std::string> valuesVec;
	if (_values != nullptr) {
		for (size_t i = 0; _values[i] != nullptr; ++i) {
			valuesVec.emplace_back(_values[i]);
		}
	}
	node->settings = strategos::EnumSettings{ std::move(valuesVec) };
	return node;
}

void AddCmdNodeChild(bp_cmd_node* _parent, bp_cmd_node* _child) {
	_parent->children.push_back(_child);
}

void SetCmdNodeAction(const bp_api* _api, bp_cmd_node* _node, bp_cmd_action_fn _action, void* _userData) {
	_node->action = [_action, _api, _userData](const strategos::CmdNode& _cmdNode, void* _cmdCtxPtr) {
		const bp_cmd_action_ctx context{ .cmdNode = _cmdNode, .cmdCtx = CmdCtx(_cmdCtxPtr) };
		_action(_api, &context, _userData);
	};
}

void SetCmdNodeDescription(bp_cmd_node* _node, const char* _description) {
	_node->description = _description;
}

void SetCmdNodeOpFlag(bp_cmd_node* _node) {
	_node->requiresOperator = true;
}

void SendCmdActionFeedback(const bp_cmd_action_ctx* _ctx, const char* _message) {
	SendFeedback(_ctx->cmdCtx, _message);
}

bp_entity* GetCmdActionExecutor(const bp_cmd_action_ctx* _ctx) {
	return reinterpret_cast<bp_entity*>(_ctx->cmdCtx.executionEntity);
}

bool GetCmdStringArg(const bp_cmd_action_ctx* _ctx, const char* _name, const char** _out) {
	if (auto value = _ctx->cmdNode.get_arg<std::string>(_name)) {
		*_out = value->c_str();
		return true;
	}
	return false;
}

bool GetCmdIntegerArg(const bp_cmd_action_ctx* _ctx, const char* _name, int* _out) {
	if (auto value = _ctx->cmdNode.get_arg<int>(_name)) {
		*_out = *value;
		return true;
	}
	return false;
}

bool GetCmdFloatArg(const bp_cmd_action_ctx* _ctx, const char* _name, float* _out) {
	if (auto value = _ctx->cmdNode.get_arg<float>(_name)) {
		*_out = *value;
		return true;
	}
	return false;
}

bool GetCmdBooleanArg(const bp_cmd_action_ctx* _ctx, const char* _name, bool* _out) {
	if (auto value = _ctx->cmdNode.get_arg<bool>(_name)) {
		*_out = *value;
		return true;
	}
	return false;
}

bool GetCmdEnumArg(const bp_cmd_action_ctx* _ctx, const char* _name, int* _out) {
	if (auto value = _ctx->cmdNode.get_arg<int>(_name)) {
		*_out = *value;
		return true;
	}
	return false;
}

bool GetCmdVec3Arg(const bp_cmd_action_ctx* _ctx, const char* _name, bp_cmd_vec3* _out) {
	if (auto value = _ctx->cmdNode.get_arg<strategos::Vec3>(_name)) {
		_out->x = value->pos[0];
		_out->y = value->pos[1];
		_out->z = value->pos[2];
		_out->relativeAxes = value->relative_axes;
		return true;
	}
	return false;
}

strategos::Node TranslateCommandTree(const bp_cmd_node* _root) {
	strategos::Node newRoot;
	// Copy everything except the extra children vector
	// NOLINTNEXTLINE(cppcoreguidelines-slicing) // Suppress object slicing warning
	static_cast<strategos::AbstractNode&>(newRoot) = *_root;

	for (auto* child : _root->children) {
		newRoot.then(TranslateCommandTree(child));
	}

	delete _root;
	return newRoot;
}

void RegisterCommand(const bp_api* _api, bp_cmd_node* _root) {
	Addon* addon = InternalGetAddon(_api);
	addon->registeredCommands.push_back(_root->name);
	addon->server->GetCommandManager().Dispatcher().add_command(TranslateCommandTree(_root));
}

bool UnregisterCommand(const bp_api* _api, const char* _name) {
	Addon* addon = InternalGetAddon(_api);
	auto it = std::ranges::find(addon->registeredCommands, _name);
	if (it == addon->registeredCommands.end())
		return false;
	addon->registeredCommands.erase(it);

	return addon->server->GetCommandManager().Dispatcher().remove_command(_name);
}

bp_api MakeAddonAPI(Addon* _addon) {
	return bp_api{
		.version = ADDON_API_VERSION,
		.internal = _addon,
		.log = { .info = LogInfo, .warning = LogWarning, .error = LogError },
		.server = { .getPlayerCount = GetPlayerCount, .getPlayerAt = GetPlayerAt, .stop = ServerStop, .getMsptAverage = ServerGetMsptAverage, .getTpsAverage = ServerGetTpsAverage, .getVersion = ServerGetVersion,
			.getWorld = ServerGetWorld, .addPlayer = ServerAddPlayer },
		.player = { .sendMessage = PlayerSendMessage, .kick = PlayerKick, .getUsername = PlayerGetUsername, .getEntity = PlayerGetEntity,
			.getSlot = PlayerGetSlot, .setSlot = PlayerSetSlot, .getHeldSlot = PlayerGetHeldSlot, .dropItem = PlayerDropItem,
			.move = PlayerMove, .dig = PlayerDig, .use = PlayerUse, .attack = PlayerAttack, .swing = PlayerSwing,
			.setHeldSlot = PlayerSetHeldSlot, .respawn = PlayerRespawn, .leaveBed = PlayerLeaveBed, .isSleeping = PlayerIsSleeping },
		.entity = { .getPosition = EntityGetPosition, .setPosition = EntitySetPosition, .getWorld = EntityGetWorld, .toPlayer = EntityToPlayer,
			.getId = EntityGetId, .getType = EntityGetType, .getVelocity = EntityGetVelocity, .getHealth = EntityGetHealth, .setHealth = EntitySetHealth,
			.damage = EntityDamage, .getTarget = EntityGetTarget, .getItem = EntityGetItem },
		.world = { .setBlock = SetBlock, .getBlock = GetBlock, .sendBlockUpdate = SendBlockUpdate,
			.getDimension = WorldGetDimension, .getTime = WorldGetTime, .isChunkLoaded = WorldIsChunkLoaded, .getLight = WorldGetLight,
			.getEntities = WorldGetEntities, .getEntityById = WorldGetEntityById, .getContainerSlot = WorldGetContainerSlot, .setContainerSlot = WorldSetContainerSlot },
		.cmd = { .makeNode = MakeCommandNode,
			.makeIntegerEx = MakeIntegerCmdNode,
			.makeFloatEx = MakeFloatCmdNode,
			.makeEnum = MakeEnumCmdNode,
			.addChild = AddCmdNodeChild,
			.sendActionFeedback = SendCmdActionFeedback,
			.getActionExecutor = GetCmdActionExecutor,
			.getStringArg = GetCmdStringArg,
			.getIntegerArg = GetCmdIntegerArg,
			.getFloatArg = GetCmdFloatArg,
			.getBooleanArg = GetCmdBooleanArg,
			.getEnumArg = GetCmdEnumArg,
			.getVec3Arg = GetCmdVec3Arg,
			.setAction = SetCmdNodeAction,
			.setDescription = SetCmdNodeDescription,
			.requireOperator = SetCmdNodeOpFlag,
			.registerCommand = RegisterCommand,
			.unregisterCommand = UnregisterCommand,
			.execute = ExecuteCommand }
	};
}