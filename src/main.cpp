#include "zarchive/zarchivewriter.h"
#include "zarchive/zarchivereader.h"

#include <vector>
#include <fstream>
#include <filesystem>
#include <cassert>
#include <optional>
#include <thread>
#include <string>
#include <algorithm>
#include <utility>
#include <stdexcept>
#include <limits>
#include <memory>
#include <cstring>

#include "sha_256.h"

#include <stdio.h>

namespace fs = std::filesystem;

void PrintHelp()
{
	puts("Usage:\n");
	puts("KYL4-Packer.exe <input_directory> [output_file.zar] [--level 3..12] [--threads 1..16] [--max-size-gb N] [--verify|--no-verify]");
	puts("KYL4-Packer.exe <archive.zar> [output_directory]");
	puts("Defaults: HC level 12, up to 16 hardware threads, 280 GB output ceiling, verification enabled.");
	puts("Verification checks SHA-256 and compares every file; --no-verify disables it.");
}

bool ExtractFile(ZArchiveReader* reader, std::string_view srcPath, const fs::path& path)
{
	ZArchiveNodeHandle fileHandle = reader->LookUp(srcPath, true, false);
	if (fileHandle == ZARCHIVE_INVALID_NODE)
	{
		puts("Unable to extract file:");
		puts(std::string(srcPath).c_str());
		return false;
	}

	std::vector<uint8_t> buffer;
	buffer.resize(64 * 1024);

	std::ofstream fileOut(path, std::ios_base::binary | std::ios_base::out | std::ios_base::trunc);
	if (!fileOut.is_open())
	{
		puts("Unable to write file:");
		puts(path.generic_string().c_str());
	}
	uint64_t readOffset = 0;
	while (true)
	{
		uint64_t bytesRead = reader->ReadFromFile(fileHandle, readOffset, buffer.size(), buffer.data());
		if (bytesRead == 0)
			break;
		fileOut.write((const char*)buffer.data(), bytesRead);
		readOffset += bytesRead;
	}
	if (readOffset != reader->GetFileSize(fileHandle))
		return false;

	return true;
}

bool ExtractRecursive(ZArchiveReader* reader, std::string srcPath, fs::path outputDirectory)
{
	ZArchiveNodeHandle dirHandle = reader->LookUp(srcPath, false, true);
	if (dirHandle == ZARCHIVE_INVALID_NODE)
		return false;
	std::error_code ec;
	fs::create_directories(outputDirectory);
	uint32_t numEntries = reader->GetDirEntryCount(dirHandle);
	for (uint32_t i = 0; i < numEntries; i++)
	{
		ZArchiveReader::DirEntry dirEntry;
		if (!reader->GetDirEntry(dirHandle, i, dirEntry))
		{
			puts("Directory contains invalid node");
			return false;
		}
		puts(std::string(srcPath).append("/").append(dirEntry.name).c_str());
		if (dirEntry.isDirectory)
		{
			ExtractRecursive(reader, std::string(srcPath).append("/").append(dirEntry.name), outputDirectory / dirEntry.name);
		}
		else
		{
			// extract file
			if (!ExtractFile(reader, std::string(srcPath).append("/").append(dirEntry.name), outputDirectory / dirEntry.name))
				return false;
		}
	}
	return true;
}

int Extract(fs::path inputFile, fs::path outputDirectory)
{
	std::error_code ec;
	if (!fs::exists(inputFile, ec))
	{
		puts("Unable to find archive file");
		return -10;
	}

	ZArchiveReader* reader = ZArchiveReader::OpenFromFile(inputFile);
	if (!reader)
	{
		puts("Failed to open ZArchive");
		return -11;
	}
	bool r = ExtractRecursive(reader, "", outputDirectory);
	if (!r)
	{
		puts("Extraction failed");
		delete reader;
		return -12;
	}
	delete reader;
	return 0;
}

struct PackContext
{
	fs::path outputFilePath;
	std::ofstream currentOutputFile;
	uint64_t maxBytes{ 280ULL * 1000 * 1000 * 1000 };
	uint64_t bytesWritten{ 0 };
	bool hasError{false};
	bool sizeLimitReached{false};
};

bool _pack_NewOutputFile(const int32_t partIndex, void* ctx)
{
	(void)partIndex;
	PackContext* packContext = (PackContext*)ctx;
	packContext->currentOutputFile = std::ofstream(packContext->outputFilePath, std::ios::binary | std::ios::out | std::ios::trunc);
	if (!packContext->currentOutputFile.is_open())
	{
		printf("Failed to create output file: %s\n", packContext->outputFilePath.string().c_str());
		packContext->hasError = true;
	}
	return !packContext->hasError;
}

bool _pack_WriteOutputData(const void* data, size_t length, void* ctx)
{
	PackContext* packContext = (PackContext*)ctx;
	if (!packContext->currentOutputFile.is_open() || packContext->hasError)
		return false;
	if (length > packContext->maxBytes - packContext->bytesWritten)
	{
		packContext->sizeLimitReached = true;
		packContext->hasError = true;
		return false;
	}
	packContext->currentOutputFile.write((const char*)data, length);
	packContext->hasError = !packContext->currentOutputFile.good();
	if (!packContext->hasError)
		packContext->bytesWritten += length;
	return !packContext->hasError;
}

bool _verifyArchiveHash(const fs::path& archivePath)
{
	std::ifstream file(archivePath, std::ios::binary | std::ios::ate);
	if (!file.is_open())
		return false;
	std::streamoff endOffset = file.tellg();
	if (endOffset <= (std::streamoff)sizeof(_ZARCHIVE::Footer))
		return false;
	uint64_t fileSize = (uint64_t)endOffset;
	uint64_t footerOffset = fileSize - sizeof(_ZARCHIVE::Footer);
	_ZARCHIVE::Footer footer{};
	file.seekg((std::streamoff)footerOffset, std::ios::beg);
	file.read((char*)&footer, sizeof(footer));
	if (file.gcount() != sizeof(footer))
		return false;
	_ZARCHIVE::Footer::Deserialize(&footer, &footer);
	if (footer.totalSize != fileSize)
		return false;
	uint8_t expectedHash[SIZE_OF_SHA_256_HASH];
	memcpy(expectedHash, footer.integrityHash, sizeof(expectedHash));
	struct Sha_256 shaCtx;
	uint8_t computedHash[SIZE_OF_SHA_256_HASH];
	sha_256_init(&shaCtx, computedHash);
	std::vector<uint8_t> buffer(1024 * 1024);
	uint64_t offset = 0;
	while (offset < footerOffset)
	{
		uint64_t remaining = footerOffset - offset;
		uint32_t amount = (uint32_t)(remaining < sizeof(buffer) ? remaining : sizeof(buffer));
		file.clear();
		file.seekg((std::streamoff)offset, std::ios::beg);
		file.read((char*)buffer.data(), amount);
		if (file.gcount() != amount)
			return false;
		sha_256_write(&shaCtx, buffer.data(), amount);
		offset += amount;
	}
	memset(footer.integrityHash, 0, sizeof(footer.integrityHash));
	_ZARCHIVE::Footer serializedFooter;
	_ZARCHIVE::Footer::Serialize(&footer, &serializedFooter);
	sha_256_write(&shaCtx, &serializedFooter, sizeof(serializedFooter));
	sha_256_close(&shaCtx);
	return memcmp(expectedHash, computedHash, sizeof(expectedHash)) == 0;
}

bool _countArchiveFiles(ZArchiveReader& reader, uint64_t& fileCount)
{
	ZArchiveNodeHandle root = reader.LookUp("", false, true);
	if (root == ZARCHIVE_INVALID_NODE)
		return false;
	std::vector<std::pair<ZArchiveNodeHandle, std::string>> directories;
	directories.emplace_back(root, std::string());
	while (!directories.empty())
	{
		auto [directory, parentPath] = std::move(directories.back());
		directories.pop_back();
		uint32_t count = reader.GetDirEntryCount(directory);
		for (uint32_t i = 0; i < count; ++i)
		{
			ZArchiveReader::DirEntry entry;
			if (!reader.GetDirEntry(directory, i, entry))
				return false;
			if (entry.isFile)
				++fileCount;
			else if (entry.isDirectory)
			{
				std::string childPath = parentPath.empty() ? std::string(entry.name) : parentPath + "/" + std::string(entry.name);
				ZArchiveNodeHandle child = reader.LookUp(childPath, false, true);
				if (child == ZARCHIVE_INVALID_NODE)
					return false;
				directories.emplace_back(child, std::move(childPath));
			}
		}
	}
	return true;
}

bool VerifyArchiveAgainstDirectory(const fs::path& inputDirectory, const fs::path& archivePath)
{
	if (!_verifyArchiveHash(archivePath))
	{
		puts("Archive SHA-256 verification failed");
		return false;
	}
	std::unique_ptr<ZArchiveReader> reader(ZArchiveReader::OpenFromFile(archivePath));
	if (!reader)
		return false;
	uint64_t sourceFileCount = 0;
	uint64_t archiveFileCount = 0;
	std::vector<uint8_t> sourceBuffer(1024 * 1024);
	std::vector<uint8_t> archiveBuffer(sourceBuffer.size());
	std::error_code ec;
	for (const auto& entry : fs::recursive_directory_iterator(inputDirectory))
	{
		if (!entry.is_regular_file())
			continue;
		++sourceFileCount;
		fs::path relativePath = fs::relative(entry.path(), inputDirectory, ec);
		if (ec)
			return false;
		std::string archiveName = relativePath.generic_string();
		ZArchiveNodeHandle handle = reader->LookUp(archiveName, true, false);
		if (handle == ZARCHIVE_INVALID_NODE)
		{
			printf("Archive is missing file: %s\n", archiveName.c_str());
			return false;
		}
		uint64_t expectedSize = fs::file_size(entry.path(), ec);
		if (ec || reader->GetFileSize(handle) != expectedSize)
			return false;
		std::ifstream sourceFile(entry.path(), std::ios::binary);
		if (!sourceFile.is_open())
			return false;
		uint64_t offset = 0;
		while (offset < expectedSize)
		{
			uint32_t amount = (uint32_t)std::min<uint64_t>(sourceBuffer.size(), expectedSize - offset);
			sourceFile.read((char*)sourceBuffer.data(), amount);
			if (sourceFile.gcount() != amount || reader->ReadFromFile(handle, offset, amount, archiveBuffer.data()) != amount || memcmp(sourceBuffer.data(), archiveBuffer.data(), amount) != 0)
			{
				printf("Archive data mismatch: %s at offset %llu\n", archiveName.c_str(), (unsigned long long)offset);
				return false;
			}
			offset += amount;
		}
		if ((sourceFileCount % 1000) == 0)
			printf("Verified %llu files\n", (unsigned long long)sourceFileCount);
	}
	if (!_countArchiveFiles(*reader, archiveFileCount) || archiveFileCount != sourceFileCount)
		return false;
	printf("Verified %llu files and archive SHA-256\n", (unsigned long long)sourceFileCount);
	return true;
}

int Pack(fs::path inputDirectory, fs::path outputFile, int compressionLevel, size_t workerCount, bool verifyOutput, uint64_t maxBytes)
{
	std::vector<uint8_t> buffer;
	buffer.resize(64 * 1024);

	std::error_code ec;
	uint64_t totalInputBytes = 0;
	for (const auto& entry : fs::recursive_directory_iterator(inputDirectory))
	{
		if (!entry.is_regular_file())
			continue;
		uint64_t fileBytes = entry.file_size(ec);
		if (ec || fileBytes > std::numeric_limits<uint64_t>::max() - totalInputBytes)
		{
			puts("Failed to inspect input directory sizes");
			return -15;
		}
		totalInputBytes += fileBytes;
	}
	PackContext packContext;
	packContext.outputFilePath = outputFile;
	packContext.maxBytes = maxBytes;
	ZArchiveWriter zWriter(_pack_NewOutputFile, _pack_WriteOutputData, &packContext, compressionLevel, workerCount);
	auto outputFailure = [&packContext]()
	{
		if (packContext.sizeLimitReached)
			puts("Output size limit reached; increase --max-size-gb to continue");
		return -16;
	};
	if (packContext.hasError || zWriter.HasError())
		return outputFailure();
	uint64_t processedInputBytes = 0;
	uint64_t nextProgressReport = 1024ULL * 1024 * 1024;
	for (auto const& dirEntry : fs::recursive_directory_iterator(inputDirectory))
	{
		fs::path pathEntry = fs::relative(dirEntry.path(), inputDirectory, ec);
		if (ec)
		{
			puts("Failed to resolve an input path");
			return -15;
		}
		if (dirEntry.is_directory())
		{
			if (!zWriter.MakeDir(pathEntry.generic_string().c_str(), false))
			{
				printf("Failed to create directory %s\n", pathEntry.string().c_str());
				return -13;
			}
		}
		else if (dirEntry.is_regular_file())
		{
			if (!zWriter.StartNewFile(pathEntry.generic_string().c_str()))
			{
				printf("Failed to create archive file %s\n", pathEntry.string().c_str());
				return -14;
			}
			std::ifstream inputFile(inputDirectory / pathEntry, std::ios::binary);
			if (!inputFile.is_open())
			{
				printf("Failed to open input file %s\n", pathEntry.string().c_str());
				return -15;
			}
			while( true )
			{
				inputFile.read((char*)buffer.data(), buffer.size());
				std::streamsize readBytes = inputFile.gcount();
				if (readBytes > 0)
				{
					zWriter.AppendData(buffer.data(), (size_t)readBytes);
					processedInputBytes += (uint64_t)readBytes;
					if (processedInputBytes >= nextProgressReport)
					{
						printf("Input processed: %.2f / %.2f GB\n", (double)processedInputBytes / 1e9, (double)totalInputBytes / 1e9);
						nextProgressReport = processedInputBytes + 1024ULL * 1024 * 1024;
					}
					if (zWriter.HasError())
						return outputFailure();
				}
				if (inputFile.bad() || (inputFile.fail() && !inputFile.eof()))
				{
					printf("Failed to read input file: %s\n", (inputDirectory / pathEntry).string().c_str());
					return -15;
				}
				if (inputFile.eof())
					break;
			}
		}
		if (packContext.hasError)
		{
			return outputFailure();
		}
	}
	if (!zWriter.Finalize())
		return outputFailure();
	packContext.currentOutputFile.flush();
	if (!packContext.currentOutputFile.good())
		return -16;
	packContext.currentOutputFile.close();
	if (packContext.currentOutputFile.fail())
		return -16;
	if (verifyOutput && !VerifyArchiveAgainstDirectory(inputDirectory, outputFile))
		return -17;
	return 0;
}

int main(int argc, char* argv[])
{
	if (argc <= 1)
	{
		PrintHelp();
		return 0;
	}
	if (argc == 2 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h"))
	{
		PrintHelp();
		return 0;
	}
	std::vector<std::string> positionalArgs;
	int compressionLevel = 12;
	unsigned int availableThreads = std::thread::hardware_concurrency();
	size_t workerCount = availableThreads == 0 ? 1 : std::min(16u, availableThreads);
	uint64_t maxSizeGb = 280;
	bool verifyOutput = true;
	for (int i = 1; i < argc; i++)
	{
		std::string arg = argv[i];
		if (arg == "--verify")
		{
			verifyOutput = true;
		}
		else if (arg == "--no-verify")
		{
			verifyOutput = false;
		}
		else if (arg == "--level" || arg == "--threads" || arg == "--max-size-gb")
		{
			if (i + 1 >= argc)
			{
				PrintHelp();
				return -1;
			}
			try
			{
				int value = std::stoi(argv[++i]);
				if (arg == "--level")
					compressionLevel = value;
				else if (arg == "--threads")
					workerCount = (size_t)value;
				else if (value > 0)
					maxSizeGb = (uint64_t)value;
				else
					throw std::invalid_argument("size must be positive");
			}
			catch (...)
			{
				printf("Invalid value for %s\n", arg.c_str());
				return -1;
			}
		}
		else
		{
			positionalArgs.emplace_back(std::move(arg));
		}
	}
	if (positionalArgs.empty() || positionalArgs.size() > 2 || compressionLevel < 3 || compressionLevel > 12 || workerCount < 1 || workerCount > 16 || maxSizeGb > UINT64_MAX / 1000000000ULL)
	{
		PrintHelp();
		return -1;
	}
	std::optional<std::string> strInput = positionalArgs[0];
	std::optional<std::string> strOutput;
	if (positionalArgs.size() == 2)
		strOutput = positionalArgs[1];

	if (strInput)
	{
		std::error_code ec;
		fs::path p(*strInput);
		if (fs::is_regular_file(p, ec))
		{
			// extract
			fs::path outputDirectory;
			if (!strOutput)
			{
				fs::path defaultOutputPath = p.parent_path() / (p.stem().filename().string().append("_extracted"));
				outputDirectory = defaultOutputPath;
				printf("Extracting to: %s\n", outputDirectory.generic_string().c_str());
			}
			else
				outputDirectory = *strOutput;
			if (fs::exists(outputDirectory, ec) && !fs::is_directory(outputDirectory, ec))
			{
				puts("The specified output path is not a valid directory");
				return -3;
			}
			fs::create_directories(outputDirectory, ec);
			if (!fs::exists(outputDirectory, ec))
			{
				puts("Failed to create output directory");
				return -4;
			}
			return Extract(p, outputDirectory);
		}
		else if(fs::is_directory(p, ec))
		{
			// pack
			fs::path outputFile;
			if (!strOutput)
			{
				fs::path defaultOutputPath = p.parent_path() / (p.stem().filename().string().append(".zar"));
				outputFile = defaultOutputPath;
				printf("Outputting to: %s\n", outputFile.generic_string().c_str());
			}
			else
				outputFile = *strOutput;
			if ((fs::exists(outputFile, ec) && !fs::is_regular_file(outputFile, ec)))
			{
				puts("The specified output path is not a valid file");
				return -10;
			}
			if ((fs::exists(outputFile, ec) && fs::is_regular_file(outputFile, ec)))
			{
				puts("The output file already exists");
				return -11;
			}
			fs::path outputDirectory = outputFile.parent_path().empty() ? fs::current_path(ec) : outputFile.parent_path();
			fs::space_info availableSpace = fs::space(outputDirectory, ec);
			if (ec || availableSpace.available < maxSizeGb * 1000000000ULL)
			{
				puts("Insufficient free space for the configured output ceiling");
				return -12;
			}
			int r = -18;
			try
			{
				r = Pack(p, outputFile, compressionLevel, workerCount, verifyOutput, maxSizeGb * 1000000000ULL);
			}
			catch (const std::exception& exception)
			{
				printf("Packing failed: %s\n", exception.what());
			}
			catch (...)
			{
				puts("Packing failed with an unknown error");
			}
			if (r != 0)
			{
				// delete incomplete output file
				fs::remove(outputFile, ec);
			}
			return r;
		}
		else
		{
			puts("Input path is not a valid file or directory");
			return -1;
		}
	}
	return 0;
}
